#!/usr/bin/env python3
"""Live Mac OS 9.2.2 v02.28 Input UX Contracts runner (issue #205 Section 3).

Runs three clean-room live contracts against an owned installed Mac OS 9.2.2
image on `newworld-native-product-v0228` (private APFS clone, shared
`/tmp/ns-boot-flock` lease, `NS_RTC_EPOCH=3879103029`, `NS_UI_AUTH=1`,
`NS_M18_SDL_CURSOR_TRACE=1`, clean `Special -> Shut Down`):

  1. --mode alert-capture:
     Dismissing a foreground guest modal Alert(128) while relative mouse
     capture (`mouse_rel_mode=True`) is active, steering solely with
     `mouse_motion_rel` + `input_button` (no absolute pointer fallback),
     verifying foreground ownership, single OK dismissal, zero stray clicks,
     and resumed relative motion immediately after dismissal; plus absolute
     pointer control, keyboard dismissal control, and a live background-dialog
     control (`BgDialogProbe` open behind foreground `InputUxProbe`, verifying
     zero capture disruption and zero clicks on the background dialog).
     Note: real macOS Cocoa host focus-stealing is honestly marked UNMEASURED
     on headless runs and verified offline in `test_input_ux_contracts.py`.

  2. --mode cursor-latency:
     Compares idle (0 VRAM writes) vs. animated (~60 Hz QuickDraw FillRect)
     desktop cursor latency across available pointer modes (`absolute` default
     `hardcursor=false`, `relative` grabbed `mouse_rel_mode=True`, and optional
     `--hardcursor` Direct Pointer mode). Measures BOTH guest cursor arrival
     (`MTemp [0x0828]` via `INPUT_CURSOR_POINT`) AND host visible cursor
     presentation (`present_frames` via `GET_STATS` + `[SDL-CURSOR]` trace),
     reporting p50/p95/max latencies and stale-frame counts, while proving that
     idle ATI hardware-cursor moves leave the base `CONSOLE_FRAME` SHM pixels
     unchanged (demonstrating why a visible cursor witness is required).

  3. --mode cmd-period-cancel:
     Exercises Command-period (`0x37` + `0x2f`) cancellation using ONLY
     existing authorized `RPC_METHOD_INPUT_KEY` edges (zero new listeners):
       - wrong-target refusal control (refuses when foreground != target,
         emits 0 key events),
       - responsive blocked operation (positive control: cancels cleanly,
         releases both Command and Period, verified by follow-up unmodified
         key `'k'` with `cmd_mod=0`),
       - non-polling 5-second guest spin (timeout negative control: reports
         explicit `CANCEL_TIMEOUT`, releases modifiers cleanly, verified by
         follow-up unmodified key `'m'` once the bounded spin completes).
     Note: live physical-hardware takeover interrupt is honestly marked
     UNMEASURED on headless runs and verified offline in Rust
     (`SheepStation/core/src/mcp/control.rs`) and `test_input_ux_contracts.py`.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack
from dataclasses import asdict, dataclass
import json
import math
import os
from pathlib import Path
import re
import secrets
import select
import shutil
import subprocess
import sys
import threading
import time
from typing import Any, Callable

from run_ati_pixel_witness import build_testout_disk, read_testout_journal
from sse2e import (
    drive,
    failure_bundle,
    fast_path,
    finder as finder_ui,
    guards,
    hilite,
    journey,
    modal_alert,
    native_nvram,
    newworld,
    rpc as rpc_mod,
    session,
    shutdown_wait,
    uidump,
    waits,
)
from sse2e.driver import UiDriver
from sse2e.rpc import (
    METHOD_INPUT_LOCKOUT,
    METHOD_MOUSE_GRAB,
    METHOD_RAISE_WINDOW,
    RPC_MESSAGE_ACK,
    RPC_MESSAGE_END,
    RPC_MESSAGE_REPLY,
    RPC_MESSAGE_START,
    RPC_TYPE_INT32,
    RpcClient,
    RpcError,
    RpcTimeoutError,
    RpcUnavailableError,
)

PROFILE = "newworld-native-product-v0228"
RTC_EPOCH_PIN = "3879103029"
DEFAULT_PROBE_DIR = Path(__file__).resolve().parents[1] / "build" / "guest-input-ux-probe"
DEFAULT_PROBE = DEFAULT_PROBE_DIR / "InputUxProbe.bin"
DEFAULT_BG_PROBE = DEFAULT_PROBE_DIR / "BgDialogProbe.bin"
APP_NAME = "InputUxProbe"
BG_APP_NAME = "BgDialogProbe"
POWERDOWN = session.POWERDOWN_ACK_MARKER

MAC_KEY_COMMAND = 0x37
MAC_KEY_PERIOD = 0x2F
MAC_KEY_SHIFT = 0x38
MAC_KEY_LCTRL = 0x36  # Raw ADB Left Control (adb_keycodes.h); 0x3b is ADB Left Arrow
MAC_KEY_RCTRL = 0x7D  # Raw ADB Right Control (adb_keycodes.h); 0x3e is ADB Up Arrow
MAC_KEY_C = 0x08
RESET = session.RESET_ACK_MARKER

_PRESENT_FRAMES_RE = re.compile(r"\bpresent_frames=(\d+)\b")
_SDL_CURSOR_RE = re.compile(
    r"^\[SDL-CURSOR\] #(\d+) (-?\d+),(-?\d+) -> (-?\d+),(-?\d+) delta=(-?\d+),(-?\d+)$",
    re.M,
)
_MOUSE_CAPTURE_RE = re.compile(
    r"^\[input\] mouse capture=(ON|OFF) source=([^\s]+)$",
    re.M,
)

MACOS_OS_INPUT_PROVENANCE = "macos-os-input/orca-computer"
COCOA_DECOY_PROVENANCE = "macos-os-input/cocoa-decoy-activate"


def parse_mouse_capture_events(log_text: str) -> list[dict[str, str]]:
    """Parse `[input] mouse capture=ON|OFF source=...` transitions from emulator boot.log."""
    return [
        {"state": m.group(1), "source": m.group(2)}
        for m in _MOUSE_CAPTURE_RE.finditer(log_text or "")
    ]


def score_cocoa_window_live(
    focus_steal: dict[str, Any],
    takeover: dict[str, Any],
    journal: str,
) -> dict[str, Any]:
    """Verify real-window macOS Cocoa focus-steal and OS-level takeover mid-Cmd-. contracts."""
    fs_prov = str(focus_steal.get("input_provenance", ""))
    if not fs_prov.startswith("macos-os-input"):
        raise RuntimeError(f"focus-steal missing macos-os-input provenance: {fs_prov!r}")
    if not focus_steal.get("initial_grab_on"):
        raise RuntimeError("focus-steal never achieved initial SDL3 mouse capture=ON")
    if not focus_steal.get("focus_lost_event"):
        raise RuntimeError("focus-steal did not receive RPC focus_changed(focused=false)")
    if not focus_steal.get("focus_lost_ungrab"):
        raise RuntimeError("focus-steal did not emit [input] mouse capture=OFF source=focus-lost")
    refocus_evt = focus_steal.get("refocus_event") or {}
    if refocus_evt.get("event") != "focus_changed" or refocus_evt.get("focused") is not True:
        raise RuntimeError(
            f"focus-steal did not observe focus_changed(focused=true) on refocus: {refocus_evt}"
        )
    if int(focus_steal.get("regrab_count_after_refocus", -1)) != 0:
        raise RuntimeError(
            "capture auto-regrabbed on window refocus: "
            f"regrab_count_after_refocus={focus_steal.get('regrab_count_after_refocus')!r}"
        )
    if not focus_steal.get("explicit_regrab_on"):
        raise RuntimeError("explicit re-engagement of mouse capture after focus-steal failed")
    if not focus_steal.get("final_capture_released"):
        raise RuntimeError("mouse capture was not released cleanly in focus-steal teardown")

    tk_prov = str(takeover.get("input_provenance", ""))
    if not tk_prov.startswith("macos-os-input"):
        raise RuntimeError(f"takeover missing macos-os-input provenance: {tk_prov!r}")
    dlg_res = takeover.get("dialog_takeover") or {}
    if dlg_res.get("status") != "TAKEOVER_ABORT":
        raise RuntimeError(f"mid-dialog takeover did not abort cleanly: {dlg_res}")
    if dlg_res.get("keys_sent") != [[MAC_KEY_COMMAND, 1], [MAC_KEY_COMMAND, 0]]:
        raise RuntimeError(
            f"mid-dialog takeover failed compensating Command release or sent Period: {dlg_res}"
        )
    dlg_evt = takeover.get("dialog_user_input_event") or {}
    if dlg_evt.get("event") != "user_input_observed":
        raise RuntimeError(f"mid-dialog takeover missing RPC user_input_observed event: {dlg_evt}")
    if not takeover.get("plain_period_kept_dialog_open"):
        raise RuntimeError(
            "plain Period canceled dialog after takeover (Command modifier remained stuck)"
        )

    main_res = takeover.get("main_window_takeover") or {}
    if main_res.get("status") != "TAKEOVER_ABORT":
        raise RuntimeError(f"main-window takeover did not abort cleanly: {main_res}")
    if main_res.get("keys_sent") != [[MAC_KEY_COMMAND, 1], [MAC_KEY_COMMAND, 0]]:
        raise RuntimeError(
            f"main-window takeover failed compensating Command release or sent Period: {main_res}"
        )
    main_evt = takeover.get("main_window_user_input_event") or {}
    if main_evt.get("event") != "user_input_observed":
        raise RuntimeError(
            f"main-window takeover missing RPC user_input_observed event: {main_evt}"
        )

    lines = [ln.strip() for ln in journal.splitlines() if ln.strip()]
    if any(ln.startswith(("FAIL ", "ERROR ")) for ln in lines):
        raise RuntimeError(
            f"InputUxProbe cocoa-window-live reported failure: "
            f"{[l for l in lines if l.startswith(('FAIL ', 'ERROR '))]}"
        )
    resp_hits = [_parse_kv_line(ln) for ln in lines if ln.startswith("PASS RESPONSIVE_CANCEL ")]
    if len(resp_hits) != 1 or resp_hits[0].get("canceled") != "1":
        raise RuntimeError(f"missing clean PASS RESPONSIVE_CANCEL in journal: {resp_hits}")
    if resp_hits[0].get("cmd_still_down") != "0" or resp_hits[0].get("period_still_down") != "0":
        raise RuntimeError(f"stuck modifier after responsive cancel: {resp_hits[0]}")

    mod_hits = [_parse_kv_line(ln) for ln in lines if ln.startswith("PASS MODIFIER_RELEASE ")]
    if not mod_hits:
        raise RuntimeError("missing PASS MODIFIER_RELEASE after takeover plain follow-up key")
    for hit in mod_hits:
        if (
            hit.get("cmd_mod") != "0"
            or hit.get("cmd_key") != "0"
            or hit.get("period_key") != "0"
        ):
            raise RuntimeError(f"stuck Command modifier on follow-up plain key: {hit}")

    return {
        "focus_steal_verified": True,
        "takeover_verified": True,
        "responsive_cancel": resp_hits[0],
        "post_takeover_plain_keys": mod_hits,
    }


class Unavailable(RuntimeError):
    """Prerequisites or instruments could not be admitted."""


class CustodyError(RuntimeError):
    """Run evidence could not be bound to this invocation."""


@dataclass(frozen=True)
class CancelResult:
    status: str  # "CANCELED" | "CANCEL_TIMEOUT" | "WRONG_TARGET" | "TAKEOVER_ABORT"
    keys_sent: tuple[tuple[int, int], ...]
    elapsed_s: float
    foreground_owner: str
    detail: str = ""

    def to_dict(self) -> dict[str, Any]:
        return {
            "status": self.status,
            "keys_sent": [[k, d] for k, d in self.keys_sent],
            "elapsed_s": round(self.elapsed_s, 4),
            "foreground_owner": self.foreground_owner,
            "detail": self.detail,
        }


def parse_present_frames(stats_text: str) -> int:
    match = _PRESENT_FRAMES_RE.search(stats_text or "")
    if not match:
        raise RuntimeError(f"GET_STATS reply missing present_frames=: {stats_text!r}")
    return int(match.group(1))


def parse_sdl_cursor_trace(log_text: str) -> list[dict[str, int]]:
    rows: list[dict[str, int]] = []
    for m in _SDL_CURSOR_RE.finditer(log_text or ""):
        rows.append(
            {
                "seq": int(m.group(1)),
                "old_x": int(m.group(2)),
                "old_y": int(m.group(3)),
                "x": int(m.group(4)),
                "y": int(m.group(5)),
                "dx": int(m.group(6)),
                "dy": int(m.group(7)),
            }
        )
    return rows


def percentile(values: list[float], pct: float) -> float:
    if not values:
        raise ValueError("cannot compute percentile of empty sequence")
    ordered = sorted(float(v) for v in values)
    if len(ordered) == 1:
        return ordered[0]
    rank = (pct / 100.0) * (len(ordered) - 1)
    lo = int(math.floor(rank))
    hi = int(math.ceil(rank))
    if lo == hi:
        return ordered[lo]
    frac = rank - lo
    return ordered[lo] * (1.0 - frac) + ordered[hi] * frac


def summarize_latency_samples(
    samples: list[dict[str, Any]],
    *,
    require_visible_witness: bool = True,
) -> dict[str, Any]:
    """Summarize guest + host-visible cursor latency samples (p50/p95/max + stale frames).

    Refuses to score as valid if `require_visible_witness` is True and any sample
    lacks an authenticated host-visible cursor update (`visible_updated=True`).
    """
    if not samples:
        raise RuntimeError("cursor latency summary requires at least one sample")
    guest_ms: list[float] = []
    visible_ms: list[float] = []
    stale_frames_list: list[int] = []
    missing_visible = 0
    for idx, sample in enumerate(samples):
        if not sample.get("guest_updated"):
            raise RuntimeError(f"cursor sample #{idx} never observed guest cursor update")
        guest_ms.append(float(sample["guest_latency_ms"]))
        if sample.get("visible_updated"):
            visible_ms.append(float(sample["visible_latency_ms"]))
            stale_frames_list.append(int(sample.get("stale_frames", 0)))
        else:
            missing_visible += 1
    if require_visible_witness and missing_visible > 0:
        raise RuntimeError(
            f"host-visible cursor witness missing on {missing_visible}/{len(samples)} samples "
            "(framebuffer pixel diffs alone cannot certify host-drawn cursor updates)"
        )
    return {
        "count": len(samples),
        "missing_visible_witness": missing_visible,
        "guest_p50_ms": round(percentile(guest_ms, 50.0), 2),
        "guest_p95_ms": round(percentile(guest_ms, 95.0), 2),
        "guest_max_ms": round(max(guest_ms), 2),
        "visible_p50_ms": round(percentile(visible_ms, 50.0), 2) if visible_ms else None,
        "visible_p95_ms": round(percentile(visible_ms, 95.0), 2) if visible_ms else None,
        "visible_max_ms": round(max(visible_ms), 2) if visible_ms else None,
        "stale_frames_p50": round(percentile([float(x) for x in stale_frames_list], 50.0), 2)
        if stale_frames_list
        else None,
        "stale_frames_p95": round(percentile([float(x) for x in stale_frames_list], 95.0), 2)
        if stale_frames_list
        else None,
        "stale_frames_max": max(stale_frames_list) if stale_frames_list else None,
    }


def snapshot_owner_name(snap: uidump.Snapshot) -> str:
    """Return qualified foreground process name from a `foreground-v1` UI snapshot."""
    fg_proc = getattr(snap, "foreground_process", None)
    if fg_proc is not None and getattr(fg_proc, "name", None):
        return str(fg_proc.name).strip()
    ui_own = snap.raw.get("uiOwnership")
    if isinstance(ui_own, dict):
        if ui_own.get("status") == "QUALIFIED":
            proc = ui_own.get("process")
            if isinstance(proc, dict) and proc.get("name"):
                return str(proc["name"]).strip()
    return ""


def snapshot_process_names(snap: uidump.Snapshot) -> list[str]:
    """Return process names from a `processes='census-v1'` UI snapshot."""
    census = snap.raw.get("processCensus")
    if isinstance(census, dict):
        procs = census.get("processes")
        if isinstance(procs, list):
            return [str(p.get("name", "")) for p in procs if isinstance(p, dict)]
    return []


def verify_alert_ownership(
    snap: uidump.Snapshot,
    expected_owner: str,
    *,
    expect_modal: bool,
) -> dict[str, Any]:
    """Classify foreground/background modal ownership from a UI snapshot.

    Returns structured verdict; raises RuntimeError on ownership or modality violations.
    """
    owner = snapshot_owner_name(snap)
    verdict = modal_alert.classify(snap)
    front = snap.front_window()
    front_title = front.title if front is not None else ""
    if owner.lower() != expected_owner.lower():
        raise RuntimeError(
            f"foreground owner mismatch: expected {expected_owner!r}, got {owner!r} "
            f"(front_window={front_title!r}, modal={verdict.awaiting_input})"
        )
    if expect_modal and not verdict.awaiting_input:
        raise RuntimeError(
            f"expected blocking modal alert owned by {expected_owner!r}, "
            f"got modal={verdict.reason!r} front={front_title!r}"
        )
    if not expect_modal and verdict.awaiting_input:
        raise RuntimeError(
            f"unexpected foreground modal alert while expecting non-modal {expected_owner!r}: "
            f"{verdict.log_line()}"
        )
    return {
        "owner": owner,
        "front_title": front_title,
        "awaiting_input": verdict.awaiting_input,
        "reason": verdict.reason,
        "buttons": list(verdict.buttons),
    }


def send_command_period_cancel(
    *,
    send_key: Callable[[int, int], None],
    read_foreground_owner: Callable[[], str],
    check_canceled: Callable[[], bool],
    expected_owner: str,
    timeout_s: float = 2.0,
    hold_s: float = 0.06,
    poll_interval_s: float = 0.08,
    takeover_check: Callable[[], bool] | None = None,
    sleep_fn: Callable[[float], None] = time.sleep,
    clock_fn: Callable[[], float] = time.monotonic,
) -> CancelResult:
    """Send Command-period using ONLY authorized key-edge callbacks.

    Contract:
      1. Refuses immediately (`WRONG_TARGET`, 0 keys sent) if foreground owner != expected_owner.
      2. Aborts and releases held keys immediately (`TAKEOVER_ABORT`) if `takeover_check()` fires.
      3. Always releases every key pressed in a `finally` block, even on exception or timeout.
      4. Reports explicit `CANCEL_TIMEOUT` if `check_canceled()` stays False through `timeout_s`.
    """
    t0 = clock_fn()
    owner = (read_foreground_owner() or "").strip()
    if owner.lower() != expected_owner.lower():
        return CancelResult(
            status="WRONG_TARGET",
            keys_sent=(),
            elapsed_s=max(0.0, clock_fn() - t0),
            foreground_owner=owner,
            detail=f"expected foreground {expected_owner!r}, observed {owner!r}",
        )

    sent: list[tuple[int, int]] = []
    cmd_down = False
    period_down = False
    aborted_by_takeover = False

    def _emit(code: int, down: int) -> None:
        send_key(code, down)
        sent.append((code, down))

    try:
        if takeover_check is not None and takeover_check():
            aborted_by_takeover = True
        else:
            _emit(MAC_KEY_COMMAND, 1)
            cmd_down = True
            if hold_s > 0:
                sleep_fn(hold_s / 2.0)
            if takeover_check is not None and takeover_check():
                aborted_by_takeover = True
            else:
                _emit(MAC_KEY_PERIOD, 1)
                period_down = True
                if hold_s > 0:
                    sleep_fn(hold_s)
    finally:
        if period_down:
            _emit(MAC_KEY_PERIOD, 0)
            period_down = False
        if cmd_down:
            _emit(MAC_KEY_COMMAND, 0)
            cmd_down = False

    if aborted_by_takeover:
        return CancelResult(
            status="TAKEOVER_ABORT",
            keys_sent=tuple(sent),
            elapsed_s=max(0.0, clock_fn() - t0),
            foreground_owner=owner,
            detail="physical user takeover aborted Command-period and released held keys",
        )

    deadline = clock_fn() + max(0.0, float(timeout_s))
    while True:
        if takeover_check is not None and takeover_check():
            return CancelResult(
                status="TAKEOVER_ABORT",
                keys_sent=tuple(sent),
                elapsed_s=max(0.0, clock_fn() - t0),
                foreground_owner=owner,
                detail="physical user takeover observed while awaiting cancellation",
            )
        if check_canceled():
            return CancelResult(
                status="CANCELED",
                keys_sent=tuple(sent),
                elapsed_s=max(0.0, clock_fn() - t0),
                foreground_owner=owner,
                detail="foreground operation canceled cleanly",
            )
        rem = deadline - clock_fn()
        if rem <= 0:
            return CancelResult(
                status="CANCEL_TIMEOUT",
                keys_sent=tuple(sent),
                elapsed_s=max(0.0, clock_fn() - t0),
                foreground_owner=owner,
                detail=f"guest did not cancel within {timeout_s:.2f}s (stopped polling or ignored)",
            )
        sleep_fn(min(poll_interval_s, rem))


def _parse_kv_line(line: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for tok in line.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def score_alert_capture_journals(
    probe_journal: str,
    bg_journal: str,
) -> dict[str, Any]:
    lines = [ln.strip() for ln in probe_journal.splitlines() if ln.strip()]
    if any(ln.startswith(("FAIL ", "ERROR ")) for ln in lines):
        raise RuntimeError(
            f"InputUxProbe alert-capture reported failure: "
            f"{[l for l in lines if l.startswith(('FAIL ', 'ERROR '))]}"
        )
    if not any(ln.startswith("SUMMARY mode=alert-capture ") and "done=1" in ln for ln in lines):
        raise RuntimeError("InputUxProbe journal missing SUMMARY mode=alert-capture done=1")

    alerts: dict[str, dict[str, str]] = {}
    for tag in ("rel_capture", "abs_control", "kbd_control"):
        matches = [ln for ln in lines if ln.startswith(f"PASS ALERT_DISMISSED tag={tag} ")]
        if len(matches) != 1:
            raise RuntimeError(f"expected 1 PASS ALERT_DISMISSED for {tag}, got {len(matches)}")
        kv = _parse_kv_line(matches[0])
        if kv.get("item") != "1":
            raise RuntimeError(f"{tag}: expected OK item=1, got {kv.get('item')!r}")
        if kv.get("alert_calls") != "1":
            raise RuntimeError(f"{tag}: expected alert_calls=1, got {kv.get('alert_calls')!r}")
        if kv.get("stray_mousedown") != "0":
            raise RuntimeError(
                f"{tag}: stray mouseDown leaked onto game window ({kv.get('stray_mousedown')})"
            )
        if kv.get("front_self") != "1":
            raise RuntimeError(f"{tag}: game window not frontmost after dismissal")
        alerts[tag] = kv

    resumes = [ln for ln in lines if ln.startswith("PASS MOTION_RESUME ")]
    if not resumes:
        raise RuntimeError("missing PASS MOTION_RESUME receipt after alert dismissal")
    resume_kv = _parse_kv_line(resumes[0])
    if int(resume_kv.get("moves", "0")) <= 0 or (
        int(resume_kv.get("dx_abs", "0")) + int(resume_kv.get("dy_abs", "0"))
    ) <= 0:
        raise RuntimeError(f"post-alert resumed motion was zero: {resume_kv}")

    bg_motions = [ln for ln in lines if ln.startswith("PASS BG_DIALOG_MOTION ")]
    if not bg_motions:
        raise RuntimeError("missing PASS BG_DIALOG_MOTION receipt during background-dialog control")
    bg_motion_kv = _parse_kv_line(bg_motions[0])
    if int(bg_motion_kv.get("moves", "0")) <= 0 or bg_motion_kv.get("front_self") != "1":
        raise RuntimeError(f"background-dialog control broke foreground motion: {bg_motion_kv}")

    bg_lines = [ln.strip() for ln in bg_journal.splitlines() if ln.strip()]
    bg_status_lines = [ln for ln in bg_lines if ln.startswith("PASS BG_DIALOG_STATUS ")]
    if len(bg_status_lines) != 1:
        raise RuntimeError(f"expected 1 PASS BG_DIALOG_STATUS in bg journal, got {bg_status_lines}")
    bg_kv = _parse_kv_line(bg_status_lines[0])
    if bg_kv.get("ok_clicks") != "0" or bg_kv.get("win_clicks") != "0":
        raise RuntimeError(f"background dialog received unexpected clicks: {bg_kv}")

    return {
        "alerts": alerts,
        "motion_resume": resume_kv,
        "bg_dialog_motion": bg_motion_kv,
        "bg_dialog_status": bg_kv,
    }


def score_cmd_period_journal(journal: str) -> dict[str, Any]:
    lines = [ln.strip() for ln in journal.splitlines() if ln.strip()]
    if any(ln.startswith(("FAIL ", "ERROR ")) for ln in lines):
        raise RuntimeError(
            f"InputUxProbe cmd-period-cancel reported failure: "
            f"{[l for l in lines if l.startswith(('FAIL ', 'ERROR '))]}"
        )
    if "SUMMARY mode=cmd-period-cancel responsive=1 nonpoll=1 done=1" not in lines:
        raise RuntimeError(
            "missing SUMMARY mode=cmd-period-cancel responsive=1 nonpoll=1 done=1"
        )

    def _one(prefix: str) -> dict[str, str]:
        hits = [ln for ln in lines if ln.startswith(prefix)]
        if len(hits) != 1:
            raise RuntimeError(f"expected 1 line starting {prefix!r}, got {len(hits)}")
        return _parse_kv_line(hits[0])

    resp = _one("PASS RESPONSIVE_CANCEL ")
    if resp.get("canceled") != "1":
        raise RuntimeError(f"responsive cancel failed: {resp}")
    if resp.get("cmd_still_down") != "0" or resp.get("period_still_down") != "0":
        raise RuntimeError(f"modifier stuck immediately after Command-period: {resp}")

    mod_rel = _one("PASS MODIFIER_RELEASE ")
    if mod_rel.get("cmd_mod") != "0" or mod_rel.get("cmd_key") != "0" or mod_rel.get("period_key") != "0":
        raise RuntimeError(f"stuck modifier on post-cancel unmodified key: {mod_rel}")

    nonpoll = _one("PASS NONPOLL_FINISHED ")
    if nonpoll.get("polled_during_spin") != "0":
        raise RuntimeError(f"non-polling spin unexpectedly polled: {nonpoll}")

    post_to = _one("PASS POST_TIMEOUT_CLEAN ")
    if post_to.get("cmd_mod") != "0" or post_to.get("cmd_key") != "0" or post_to.get("period_key") != "0":
        raise RuntimeError(f"stuck modifier after timeout negative control: {post_to}")

    return {
        "responsive_cancel": resp,
        "modifier_release": mod_rel,
        "nonpoll_finished": nonpoll,
        "post_timeout_clean": post_to,
    }


def score_kbd_restart_207_journal(journal: str) -> dict[str, Any]:
    lines = [ln.strip() for ln in journal.splitlines() if ln.strip()]
    if any(ln.startswith(("FAIL ", "ERROR ")) for ln in lines):
        raise RuntimeError(
            f"InputUxProbe kbd-restart-207 reported failure: "
            f"{[l for l in lines if l.startswith(('FAIL ', 'ERROR '))]}"
        )
    readies = [_parse_kv_line(ln) for ln in lines if ln.startswith("READY mode=kbd-restart-207 ")]
    summaries = [ln for ln in lines if ln == "SUMMARY mode=kbd-restart-207 done=1"]
    if len(readies) != 2 or len(summaries) != 2:
        raise RuntimeError(
            f"expected 2 boot generations (Gen 0 + post-Restart Gen 1), "
            f"got ready={len(readies)} summary={len(summaries)}"
        )
    if readies[1].get("button_down") != "0" or readies[1].get("keys_down") != "0":
        raise RuntimeError(f"Gen 1 started with stale held inputs after Restart: {readies[1]}")

    words = [_parse_kv_line(ln) for ln in lines if ln.startswith("PASS TYPED_WORD ")]
    if len(words) < 3:
        raise RuntimeError(f"expected >= 3 PASS TYPED_WORD lines (5/15/30ms taps), got {len(words)}")
    for w in words:
        if w.get("any_cmd") != "0" or w.get("any_ctrl") != "0":
            raise RuntimeError(f"stuck modifier during tap typing: {w}")

    ctrls = [_parse_kv_line(ln) for ln in lines if ln.startswith("PASS DUAL_CTRL_CHECK ")]
    if len(ctrls) != 3:
        raise RuntimeError(f"expected 3 PASS DUAL_CTRL_CHECK lines (both/rctrl-only/none), got {len(ctrls)}")
    # 1: both held -> ctrl_mod=1 lctrl=1 rctrl=1
    if ctrls[0].get("ctrl_mod") != "1" or ctrls[0].get("lctrl") != "1" or ctrls[0].get("rctrl") != "1":
        raise RuntimeError(f"dual-Control both-held check failed: {ctrls[0]}")
    # 2: left released, right still held -> ctrl_mod=1 lctrl=0 rctrl=1
    if ctrls[1].get("ctrl_mod") != "1" or ctrls[1].get("lctrl") != "0" or ctrls[1].get("rctrl") != "1":
        raise RuntimeError(f"dual-Control single-release check failed (Control dropped early): {ctrls[1]}")
    # 3: both released -> ctrl_mod=0 lctrl=0 rctrl=0
    if ctrls[2].get("ctrl_mod") != "0" or ctrls[2].get("lctrl") != "0" or ctrls[2].get("rctrl") != "0":
        raise RuntimeError(f"dual-Control full-release check failed (Control stuck): {ctrls[2]}")

    motions = [_parse_kv_line(ln) for ln in lines if ln.startswith("PASS REL_MOTION ")]
    if len(motions) < 2:
        raise RuntimeError(f"expected >= 2 PASS REL_MOTION lines (Gen 0 recapture + Gen 1 post-restart), got {len(motions)}")
    for m in motions:
        if int(m.get("moves", "0")) <= 0 or m.get("button_down") != "0":
            raise RuntimeError(f"relative motion check failed: {m}")

    return {
        "gen0_ready": readies[0],
        "gen1_ready": readies[1],
        "typed_words": words,
        "dual_ctrl": ctrls,
        "rel_motions": motions,
    }


def _tap_key_hold(console, mac_keycode: int, hold_s: float, *, shift: bool = False) -> None:
    if shift:
        console._rpc.input_key(MAC_KEY_SHIFT, 1)
        time.sleep(0.025)
    try:
        console._rpc.input_key(mac_keycode, 1)
        time.sleep(hold_s)
        console._rpc.input_key(mac_keycode, 0)
    finally:
        if shift:
            time.sleep(0.02)
            console._rpc.input_key(MAC_KEY_SHIFT, 0)
    time.sleep(0.06)


def _restart_from_finder(guest, console, ready_timeout: int = 480):
    snap = waits.wait_for_snapshot(
        guest.snapshot, hilite.finder_authenticated, step="authenticated Finder before Restart",
        timeout=60, snapshot_timeout=15.0, lease=guest.runner, alive=guest.runner.is_running,
        capture_bundle_on_failure=False,
    )
    hilite.finder_shutdown_select(
        console,
        item_y=hilite.special_item_y(snap, ("Restart",)),
        confirm=lambda: RESET in guest.current_log_slice(),
        timeout=30,
    )
    return guest.await_same_pid_restart(ready_timeout=ready_timeout)


def _run_kbd_restart_207_live(guest, console, root: Path, ready_timeout: int = 480) -> tuple[Any, dict[str, Any]]:
    from sse2e.console_frame import resolve_mac_key_chord

    # Gen 0: tap timing (5 ms, 15 ms, 30 ms), dual-Control release, recapture motion reset.
    _launch_app_from_testout(guest, console, root, "InputUx", "launch-kbd-gen0")
    _wait_for_app_window(
        guest, console, expected_owner=APP_NAME, window_title_contains="KbdRestart207",
        expect_dialog=False, timeout=30.0,
    )
    time.sleep(0.3)

    tap_words = [
        ("tap5ms", 0.005, "Abc"),
        ("tap15ms", 0.015, "Def"),
        ("tap30ms", 0.030, "Ghi"),
    ]
    for _label, hold_s, word in tap_words:
        console.key("[")
        time.sleep(0.1)
        for ch in word:
            mods, code = resolve_mac_key_chord(ch)
            _tap_key_hold(console, code, hold_s, shift=(MAC_KEY_SHIFT in mods))
        time.sleep(0.1)
        console.key("]")
        time.sleep(0.2)

    # Dual-Control test: hold L+R Ctrl -> press 'c' -> release L Ctrl -> press 'c' -> release R Ctrl -> press 'c'.
    try:
        console._rpc.input_key(MAC_KEY_LCTRL, 1)
        time.sleep(0.05)
        console._rpc.input_key(MAC_KEY_RCTRL, 1)
        time.sleep(0.08)
        _tap_key_hold(console, MAC_KEY_C, 0.04)
        time.sleep(0.15)
        console._rpc.input_key(MAC_KEY_LCTRL, 0)
        time.sleep(0.08)
        _tap_key_hold(console, MAC_KEY_C, 0.04)
        time.sleep(0.15)
        console._rpc.input_key(MAC_KEY_RCTRL, 0)
        time.sleep(0.08)
        _tap_key_hold(console, MAC_KEY_C, 0.04)
        time.sleep(0.15)
    finally:
        console._rpc.input_key(MAC_KEY_LCTRL, 0)
        console._rpc.input_key(MAC_KEY_RCTRL, 0)

    # Recapture cycle: grab -> move -> ungrab -> re-grab -> reset -> move -> record.
    console.mouse_rel_mode(True)
    time.sleep(0.1)
    _send_relative_burst(console, steps=3, dx=8, dy=4)
    console.mouse_rel_mode(False)
    time.sleep(0.15)
    console.mouse_rel_mode(True)
    time.sleep(0.15)
    console.key("0")
    time.sleep(0.15)
    gen0_burst = _send_relative_burst(console, steps=5, dx=10, dy=6)
    console.key("m")
    time.sleep(0.2)
    console.mouse_rel_mode(False)
    console.key("q")

    _await_return_to_finder(guest, console, root, timeout=45.0)

    # Authentic Special -> Restart (same emulator PID, Cuda RESET).
    restarted = _restart_from_finder(guest, console, ready_timeout=ready_timeout)
    console = guest.attach_console()

    # Gen 1: relaunch InputUxProbe, verify zero stale held keys/buttons and clean post-Restart motion.
    _launch_app_from_testout(guest, console, root, "InputUx", "launch-kbd-gen1")
    _wait_for_app_window(
        guest, console, expected_owner=APP_NAME, window_title_contains="KbdRestart207",
        expect_dialog=False, timeout=30.0,
    )
    time.sleep(0.3)
    console.mouse_rel_mode(True)
    time.sleep(0.15)
    console.key("0")
    time.sleep(0.15)
    gen1_burst = _send_relative_burst(console, steps=5, dx=-10, dy=6)
    console.key("m")
    time.sleep(0.2)
    console.mouse_rel_mode(False)
    console.key("q")

    return console, {
        "tap_words": [{"label": l, "hold_ms": int(h * 1000), "expected": w} for l, h, w in tap_words],
        "gen0_recapture_burst": gen0_burst,
        "gen1_post_restart_burst": gen1_burst,
        "restart": asdict(restarted),
        "german_kchr_live": {
            "status": "UNMEASURED",
            "reason": (
                "installed 9.2.2 bench image uses US Roman KCHR (verified in guest journal kchr=); "
                "German QWERTZ layout-vs-hold-timing separation verified offline in test_input_kbd_pointer.py"
            ),
        },
    }


def prerequisites(system: Path | None, probe: Path, bg_probe: Path, mode: str) -> None:
    if system is None or not system.is_file():
        raise Unavailable("supply an owned installed Mac OS 9.2.2 image with --system")
    if not probe.is_file():
        raise Unavailable(f"missing {APP_NAME} binary ({probe})")
    if mode == "alert-capture" and not bg_probe.is_file():
        raise Unavailable(f"missing {BG_APP_NAME} binary ({bg_probe})")
    if mode == "cocoa-window-live":
        if sys.platform != "darwin":
            raise Unavailable("cocoa-window-live requires macOS AppKit/Cocoa host")
        if not shutil.which("swiftc"):
            raise Unavailable("cocoa-window-live requires /usr/bin/swiftc for dedicated decoy window")
        if not shutil.which("orca"):
            raise Unavailable("cocoa-window-live requires `orca` CLI for macos-os-input injection")
    try:
        session.resolve_sheep_asset("rom-newworld-922")
    except RuntimeError as exc:
        raise Unavailable(f"required v02.28 ROM unavailable: {exc}") from exc


def build_testout_with_probes(
    work: Path,
    probe: Path,
    plan_text: str,
    *,
    bg_probe: Path | None = None,
) -> Path:
    """Build writable TestOut HFS volume with InputUxProbe, optional BgDialogProbe, and :PlanData."""
    wrapped = build_testout_disk(work, probe, app_name=APP_NAME)
    bare = work / "testout.hfs"
    plan_file = work / "PlanData"
    plan_file.write_text(plan_text, encoding="ascii")
    hfs_home = work / "hfs-home"
    hfs_home.mkdir(exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    cmds: list[list[str]] = [["hmount", str(bare)]]
    if bg_probe is not None:
        cmds.append(["hcopy", "-m", str(bg_probe), f":{BG_APP_NAME}"])
    cmds.append(["hcopy", "-t", str(plan_file), ":PlanData"])
    cmds.append(["humount"])
    for cmd in cmds:
        cp = subprocess.run(cmd, env=env, text=True, capture_output=True)
        if cp.returncode != 0:
            raise RuntimeError(f"{cmd[0]} failed: {cp.stdout}{cp.stderr}")
    if wrapped.exists():
        wrapped.unlink()
    wrap = subprocess.run(
        [str(session.TOOLS_DIR / "sheep"), "media", "wrap", str(bare), "--output", str(wrapped), "--writable"],
        text=True, capture_output=True,
    )
    if wrap.returncode != 0:
        raise RuntimeError(f"sheep media wrap failed: {wrap.stdout}{wrap.stderr}")
    return wrapped


def _binary_build_id(binary_path: Path, launch_path: Path) -> str:
    if launch_path.is_file():
        kv = newworld.key_value_file(launch_path)
        bid = kv.get("binary_build_id", "")
        if bid.startswith("macho-loaded-v1:"):
            return bid
    proc = subprocess.run(
        [str(session.TOOLS_DIR / "core" / "build-identity"), str(binary_path)],
        capture_output=True, text=True, check=True,
    )
    return proc.stdout.strip().split()[0]


def _make_driver(guest, console, artifacts: Path) -> UiDriver:
    return UiDriver(
        session=guest,
        console=console,
        snapshot_transport=guest.snapshot_transport,
        dump_dir=guest.dump_dir,
        artifacts_dir=artifacts,
        guard_pipeline=guards.GuardPipeline([guards.DSErrGuard(), guards.DiskRepairGuard()]),
    )


def _launch_app_from_testout(guest, console, artifacts: Path, type_prefix: str, step_label: str) -> None:
    waits.wait_for_snapshot(
        guest.snapshot,
        hilite.finder_authenticated,
        step=f"{step_label}: authenticated Finder ready",
        timeout=90,
        snapshot_timeout=15.0,
        lease=guest.runner,
        alive=guest.runner.is_running,
        capture_bundle_on_failure=False,
    )
    driver = _make_driver(guest, console, artifacts)
    time.sleep(waits.DEFAULT_RESTORE_SETTLE_S)
    finder_ui.close_to_desktop(driver, timeout=90, step_timeout=35.0, snapshot_timeout=15.0)
    finder_ui.open_path(
        driver, ("TestOut",), close_to_desktop_first=False, focus_desktop=True,
        timeout=90, snapshot_timeout=15.0, settle_restore=None,
    )
    finder_ui.dispatch_open(driver, type_prefix, parent_title="TestOut", key_delay=0.07)


def _rpc_snapshot(console, *, ownership: str | None = None, processes: str | None = None) -> uidump.Snapshot:
    nonce = secrets.token_hex(8)
    raw = console._rpc.ui_snapshot(nonce=nonce, ownership=ownership, processes=processes)
    snap = uidump.Snapshot(raw)
    if ownership == "foreground-v1":
        snap.foreground_process = uidump.validate_foreground(raw, nonce)
    return snap


def _wait_for_app_window(
    guest,
    console,
    *,
    expected_owner: str,
    window_title_contains: str | None = None,
    expect_dialog: bool | None = None,
    timeout: float = 30.0,
) -> uidump.Snapshot:
    deadline = time.monotonic() + timeout
    last_desc = "no snapshot"
    while time.monotonic() < deadline:
        try:
            snap = _rpc_snapshot(console, ownership="foreground-v1")
            owner = snapshot_owner_name(snap)
            front = snap.front_window()
            ftitle = front.title if front is not None else ""
            fdiag = bool(front.is_dialog) if front is not None else False
            last_desc = f"owner={owner!r} front={ftitle!r} is_dialog={fdiag}"
            if owner.lower() == expected_owner.lower():
                title_ok = window_title_contains is None or (window_title_contains.lower() in ftitle.lower())
                diag_ok = expect_dialog is None or (fdiag == expect_dialog)
                if title_ok and diag_ok:
                    return snap
        except (RpcError, RpcTimeoutError, RpcUnavailableError, TimeoutError, ValueError, RuntimeError) as exc:
            last_desc = f"{type(exc).__name__}: {exc}"
        time.sleep(0.25)
    raise RuntimeError(
        f"timed out waiting for owner={expected_owner!r} title={window_title_contains!r} "
        f"dialog={expect_dialog!r} (last: {last_desc})"
    )


def _steer_relative_to(
    console,
    target_x: int,
    target_y: int,
    *,
    tolerance: int = 8,
    timeout: float = 12.0,
) -> dict[str, Any]:
    """Steer guest cursor purely via relative deltas (`mouse_motion_rel`), preserving capture."""
    deadline = time.monotonic() + timeout
    steps = 0
    last_pt: tuple[int, int] | None = None
    while time.monotonic() < deadline:
        pt = console.cursor_point()
        last_pt = pt
        if pt is not None:
            ex = target_x - pt[0]
            ey = target_y - pt[1]
            if abs(ex) <= tolerance and abs(ey) <= tolerance:
                return {"converged": True, "steps": steps, "final_point": list(pt)}
            # Small bounded deltas avoid Mac OS nonlinear mouse acceleration overshoot.
            dx = 0 if ex == 0 else max(-18, min(18, ex // 2 if abs(ex) >= 4 else (1 if ex > 0 else -1)))
            dy = 0 if ey == 0 else max(-18, min(18, ey // 2 if abs(ey) >= 4 else (1 if ey > 0 else -1)))
            console.mouse_motion_rel(dx, dy)
            steps += 1
        time.sleep(0.03)
    raise RuntimeError(
        f"relative steering did not reach ({target_x},{target_y}) within {tolerance}px "
        f"after {steps} steps (last_point={last_pt})"
    )


def _send_relative_burst(console, steps: int = 6, dx: int = 10, dy: int = 6) -> dict[str, Any]:
    before = console.cursor_point()
    for _ in range(steps):
        console.mouse_motion_rel(dx, dy)
        time.sleep(0.03)
    time.sleep(0.12)
    after = console.cursor_point()
    return {"before": list(before) if before else None, "after": list(after) if after else None, "steps": steps}


def _run_alert_capture_live(guest, console, root: Path) -> dict[str, Any]:
    # Step 1: Launch BgDialogProbe FIRST so its dialog stays open in the background.
    _launch_app_from_testout(guest, console, root, "BgDialog", "launch-bg-dialog")
    bg_open_snap = _wait_for_app_window(
        guest, console, expected_owner=BG_APP_NAME, expect_dialog=True, timeout=30.0
    )
    bg_open_verdict = verify_alert_ownership(bg_open_snap, BG_APP_NAME, expect_modal=True)

    # Step 2: Switch back to Finder (click desktop) and launch InputUxProbe on top.
    # Click empty desktop top-right (580, 35) to activate Finder without touching BgDialogProbe.
    console.click(580, 35)
    time.sleep(0.8)
    _launch_app_from_testout(guest, console, root, "InputUx", "launch-input-ux")
    fg_snap = _wait_for_app_window(
        guest, console, expected_owner=APP_NAME, window_title_contains="InputUxGame",
        expect_dialog=False, timeout=30.0,
    )
    fg_ownership = verify_alert_ownership(fg_snap, APP_NAME, expect_modal=False)

    # Verify BOTH processes exist in census-v1 (BgDialogProbe alive in background).
    census_snap = _rpc_snapshot(console, processes="census-v1")
    proc_names = snapshot_process_names(census_snap)
    if not any(n.lower() == BG_APP_NAME.lower() for n in proc_names):
        raise RuntimeError(f"BgDialogProbe missing from background process census: {proc_names}")

    # Step 3 (Control c - background dialog while foreground owns relative capture):
    # Enter relative capture mode, reset counters, feed relative motion while BgDialogProbe
    # sits behind InputUxProbe, verify foreground stays untouched.
    console.mouse_rel_mode(True)
    time.sleep(0.15)
    console.key("0")
    time.sleep(0.15)
    bg_burst = _send_relative_burst(console, steps=6, dx=10, dy=6)
    console.key("b")
    time.sleep(0.25)
    bg_check_snap = _rpc_snapshot(console, ownership="foreground-v1")
    bg_check_verdict = verify_alert_ownership(bg_check_snap, APP_NAME, expect_modal=False)

    # Step 4 (Control a - foreground modal alert WHILE relative capture stays active):
    console.key("0")
    time.sleep(0.15)
    pre_burst = _send_relative_burst(console, steps=4, dx=-8, dy=4)
    console.key("1")
    alert_rel_snap = _wait_for_app_window(
        guest, console, expected_owner=APP_NAME, expect_dialog=True, timeout=15.0
    )
    alert_rel_verdict = verify_alert_ownership(alert_rel_snap, APP_NAME, expect_modal=True)
    ok_item = uidump.find_item(alert_rel_snap.front_window(), text="OK")
    if ok_item is None or ok_item.rect is None:
        raise RuntimeError("Alert(128) OK button missing from UI_SNAPSHOT")
    ok_cx, ok_cy = ok_item.rect.center
    # Steer purely with relative deltas and click OK once (keeps relative mode ON!).
    steer_info = _steer_relative_to(console, ok_cx, ok_cy, tolerance=8, timeout=12.0)
    console._rpc.input_button(0, 1)
    time.sleep(0.06)
    console._rpc.input_button(0, 0)
    after_rel_snap = _wait_for_app_window(
        guest, console, expected_owner=APP_NAME, window_title_contains="InputUxGame",
        expect_dialog=False, timeout=15.0,
    )
    after_rel_verdict = verify_alert_ownership(after_rel_snap, APP_NAME, expect_modal=False)
    # Immediately feed post-dismissal relative motion WITHOUT re-asserting mouse_rel_mode.
    resume_burst = _send_relative_burst(console, steps=6, dx=12, dy=-6)
    console.key("r")
    time.sleep(0.25)

    # Step 5 (Absolute pointer control): exit relative mode, trigger Alert(128) via '2', click OK via absolute pointer.
    console.mouse_rel_mode(False)
    time.sleep(0.15)
    console.key("2")
    alert_abs_snap = _wait_for_app_window(
        guest, console, expected_owner=APP_NAME, expect_dialog=True, timeout=15.0
    )
    ok_abs = uidump.find_item(alert_abs_snap.front_window(), text="OK")
    if ok_abs is None or ok_abs.rect is None:
        raise RuntimeError("abs_control Alert(128) OK button missing")
    console.click_when_converged(*ok_abs.rect.center, verify_cursor=True, settle=5.0)
    _wait_for_app_window(
        guest, console, expected_owner=APP_NAME, window_title_contains="InputUxGame",
        expect_dialog=False, timeout=15.0,
    )

    # Step 6 (Keyboard dismissal control): trigger Alert(128) via '3', dismiss with Return.
    console.key("3")
    _wait_for_app_window(
        guest, console, expected_owner=APP_NAME, expect_dialog=True, timeout=15.0
    )
    console.key("return")
    _wait_for_app_window(
        guest, console, expected_owner=APP_NAME, window_title_contains="InputUxGame",
        expect_dialog=False, timeout=15.0,
    )

    # Step 7: Quit InputUxProbe ('q'), return to Finder, bring already-running
    # BgDialogProbe to front via Finder (without clicking its window/OK button!),
    # then quit BgDialogProbe ('q') so it flushes bg_dialog_journal.txt with ok_clicks=0.
    console.key("q")
    _await_return_to_finder(guest, console, root, timeout=30.0)
    _launch_app_from_testout(guest, console, root, "BgDialog", "foreground-bg-dialog")
    _wait_for_app_window(
        guest, console, expected_owner=BG_APP_NAME, expect_dialog=True, timeout=20.0
    )
    console.key("q")
    return {
        "bg_open": bg_open_verdict,
        "fg_ownership": fg_ownership,
        "process_census": proc_names,
        "bg_dialog_control": {"burst": bg_burst, "fg_after": bg_check_verdict},
        "rel_capture_alert": {
            "pre_burst": pre_burst,
            "alert_ownership": alert_rel_verdict,
            "ok_center": [ok_cx, ok_cy],
            "relative_steer": steer_info,
            "after_dismiss": after_rel_verdict,
            "resume_burst": resume_burst,
        },
        "focus_loss_live_cocoa": {
            "status": "UNMEASURED",
            "reason": (
                "headless/hidden-window live 9.2.2 cannot steal host Cocoa window focus safely; "
                "SDL_EVENT_WINDOW_FOCUS_LOST release and non-recapture contract verified offline "
                "in SheepShaver/tools/tests/test_input_ux_contracts.py"
            ),
        },
    }


def _measure_cursor_batch(
    guest,
    console,
    *,
    pointer_mode: str,
    desktop_state: str,
    trials: int = 12,
    check_shm_base_unchanged: bool = False,
) -> dict[str, Any]:
    """Run timed cursor-move trials measuring guest arrival + host visible present latency."""
    if pointer_mode == "relative":
        console.mouse_rel_mode(True)
    else:
        console.mouse_rel_mode(False)
    time.sleep(0.15)

    # Anchor starting position near center of window (300, 240).
    if pointer_mode != "relative":
        console.wait_pointer_converged(300, 240, timeout=4.0, tolerance=8)
    time.sleep(0.15)

    targets = [
        (360, 240), (360, 290), (260, 290), (260, 210),
        (380, 210), (380, 310), (240, 310), (240, 190),
        (340, 250), (280, 250), (350, 220), (290, 270),
    ]
    rel_deltas = [
        (24, 0), (0, 24), (-24, 0), (0, -24),
        (28, 12), (-28, -12), (20, -16), (-20, 16),
        (24, 8), (-24, -8), (18, 18), (-18, -18),
    ]

    shm_before_hash: int | None = None
    shm_after_hash: int | None = None
    if check_shm_base_unchanged:
        snap0 = console._capture_snapshot(timeout=5.0)
        shm_before_hash = hash(snap0.image.tobytes())

    samples: list[dict[str, Any]] = []
    for i in range(trials):
        cur_before = console.cursor_point()
        pf_before = parse_present_frames(console._rpc.get_stats())
        sdl_before = len(parse_sdl_cursor_trace(guest.log_text()))
        t0_ns = time.monotonic_ns()

        if pointer_mode == "relative":
            dx, dy = rel_deltas[i % len(rel_deltas)]
            console.mouse_motion_rel(dx, dy)
            target = None
        else:
            tx, ty = targets[i % len(targets)]
            console.pointer_move(tx, ty)
            target = (tx, ty)

        guest_ns: int | None = None
        visible_ns: int | None = None
        pf_at_visible: int | None = None
        final_pt = cur_before
        sdl_after = sdl_before

        deadline_ns = t0_ns + int(2.5 * 1e9)
        while time.monotonic_ns() < deadline_ns:
            now_ns = time.monotonic_ns()
            pt = console.cursor_point()
            if pt is not None:
                final_pt = pt
                if guest_ns is None and cur_before is not None and pt != cur_before:
                    if target is None or (abs(pt[0] - cur_before[0]) + abs(pt[1] - cur_before[1])) >= 2:
                        guest_ns = now_ns
            pf_now = parse_present_frames(console._rpc.get_stats())
            if guest_ns is not None and visible_ns is None:
                sdl_rows = parse_sdl_cursor_trace(guest.log_text())
                sdl_after = len(sdl_rows)
                if pf_now > pf_before and sdl_after > sdl_before:
                    visible_ns = now_ns
                    pf_at_visible = pf_now
                    break
            time.sleep(0.005)

        if check_shm_base_unchanged and i == trials - 1:
            snap1 = console._capture_snapshot(timeout=5.0)
            shm_after_hash = hash(snap1.image.tobytes())

        samples.append(
            {
                "trial": i,
                "pointer_mode": pointer_mode,
                "desktop_state": desktop_state,
                "before_point": list(cur_before) if cur_before else None,
                "after_point": list(final_pt) if final_pt else None,
                "present_frames_before": pf_before,
                "present_frames_at_visible": pf_at_visible,
                "sdl_cursor_events_delta": max(0, sdl_after - sdl_before),
                "stale_frames": max(0, (pf_at_visible - pf_before - 1)) if pf_at_visible is not None else None,
                "guest_updated": guest_ns is not None,
                "guest_latency_ms": round((guest_ns - t0_ns) / 1e6, 2) if guest_ns is not None else None,
                "visible_updated": visible_ns is not None,
                "visible_latency_ms": round((visible_ns - t0_ns) / 1e6, 2) if visible_ns is not None else None,
            }
        )
        time.sleep(0.04)

    summary = summarize_latency_samples(samples, require_visible_witness=True)
    out: dict[str, Any] = {
        "pointer_mode": pointer_mode,
        "desktop_state": desktop_state,
        "summary": summary,
        "samples": samples,
    }
    if check_shm_base_unchanged:
        out["shm_base_pixels_unchanged_on_idle_cursor_move"] = (
            shm_before_hash is not None and shm_before_hash == shm_after_hash
        )
    return out


def _run_cursor_latency_live(guest, console, root: Path, *, hardcursor: bool) -> dict[str, Any]:
    _launch_app_from_testout(guest, console, root, "InputUx", "launch-cursor-latency")
    _wait_for_app_window(
        guest, console, expected_owner=APP_NAME, window_title_contains="CursorLatencyProbe",
        expect_dialog=False, timeout=30.0,
    )
    time.sleep(0.4)

    modes = ("direct-pointer-hardcursor",) if hardcursor else ("absolute", "relative")
    matrix: dict[str, dict[str, Any]] = {}

    # Phase 1: IDLE desktop (zero guest VRAM draws).
    console.key("i")
    time.sleep(0.4)
    for pm in modes:
        key = f"idle:{pm}"
        matrix[key] = _measure_cursor_batch(
            guest, console,
            pointer_mode="relative" if pm == "relative" else "absolute",
            desktop_state="idle",
            trials=12,
            check_shm_base_unchanged=(pm != "relative"),
        )

    # Phase 2: ANIMATED desktop (~60 Hz continuous QuickDraw FillRect).
    console.key("a")
    time.sleep(0.4)
    for pm in modes:
        key = f"animated:{pm}"
        matrix[key] = _measure_cursor_batch(
            guest, console,
            pointer_mode="relative" if pm == "relative" else "absolute",
            desktop_state="animated",
            trials=12,
            check_shm_base_unchanged=False,
        )

    console.mouse_rel_mode(False)
    console.key("q")
    return {
        "hardcursor": hardcursor,
        "matrix": matrix,
    }


def _run_cmd_period_cancel_live(guest, console, root: Path) -> dict[str, Any]:
    _launch_app_from_testout(guest, console, root, "InputUx", "launch-cmd-period")
    _wait_for_app_window(
        guest, console, expected_owner=APP_NAME, window_title_contains="CmdPeriodProbe",
        expect_dialog=False, timeout=30.0,
    )

    def _read_owner() -> str:
        try:
            snap = _rpc_snapshot(console, ownership="foreground-v1")
            return snapshot_owner_name(snap)
        except (RpcError, RpcTimeoutError, RpcUnavailableError, TimeoutError, ValueError, RuntimeError):
            return ""

    # 1. Wrong-target negative control (must refuse and send 0 keys).
    wrong_target = send_command_period_cancel(
        send_key=lambda code, down: console._rpc.input_key(code, down),
        read_foreground_owner=_read_owner,
        check_canceled=lambda: False,
        expected_owner="WrongTargetApp",
        timeout_s=1.0,
    )
    if wrong_target.status != "WRONG_TARGET" or wrong_target.keys_sent != ():
        raise RuntimeError(f"wrong-target control failed: {wrong_target}")

    # 2. Responsive blocked operation (positive control).
    console.key("r")
    _wait_for_app_window(
        guest, console, expected_owner=APP_NAME, expect_dialog=True, timeout=15.0
    )

    def _is_dialog_gone() -> bool:
        try:
            snap = _rpc_snapshot(console, ownership="foreground-v1")
            front = snap.front_window()
            return front is not None and not front.is_dialog and "cmdperiodprobe" in front.title.lower()
        except (RpcError, RpcTimeoutError, RpcUnavailableError, TimeoutError):
            return False

    responsive = send_command_period_cancel(
        send_key=lambda code, down: console._rpc.input_key(code, down),
        read_foreground_owner=_read_owner,
        check_canceled=_is_dialog_gone,
        expected_owner=APP_NAME,
        timeout_s=6.0,
    )
    if responsive.status != "CANCELED":
        raise RuntimeError(f"responsive Command-period cancel failed: {responsive}")

    # Send unmodified follow-up key 'k' to verify Command modifier is NOT stuck.
    time.sleep(0.25)
    console.key("k")
    time.sleep(0.25)

    # 3. Non-polling stalled operation (timeout negative control).
    # Press 's' to enter 5-second pure TickCount spin with zero WaitNextEvent polling.
    # Capture foreground owner immediately before sending 's', then verify Command-period
    # reports CANCEL_TIMEOUT within 2.0s because the guest stopped polling.
    console.key("s")
    time.sleep(0.5)

    def _poll_never_cancels_while_stalled() -> bool:
        try:
            # File-poll snapshot cleanly cancels unconsumed requests on timeout
            # without risking binary RPC stream desync while the guest stops polling.
            guest.snapshot(timeout=0.35)
            return False
        except (RpcError, RpcTimeoutError, RpcUnavailableError, TimeoutError, uidump.SnapshotUnavailable):
            return False

    nonpoll_timeout = send_command_period_cancel(
        send_key=lambda code, down: console._rpc.input_key(code, down),
        read_foreground_owner=lambda: APP_NAME,  # verified frontmost immediately before 's'
        check_canceled=_poll_never_cancels_while_stalled,
        expected_owner=APP_NAME,
        timeout_s=2.0,
    )
    if nonpoll_timeout.status != "CANCEL_TIMEOUT":
        raise RuntimeError(
            f"non-polling guest did not trigger CANCEL_TIMEOUT negative control: {nonpoll_timeout}"
        )

    # Wait for bounded 5-second spin to finish naturally, then send unmodified key 'm'.
    time.sleep(4.2)
    _wait_for_app_window(
        guest, console, expected_owner=APP_NAME, window_title_contains="CmdPeriodProbe",
        expect_dialog=False, timeout=20.0,
    )
    console.key("m")
    time.sleep(0.25)
    console.key("q")

    return {
        "wrong_target_control": wrong_target.to_dict(),
        "responsive_cancel": responsive.to_dict(),
        "nonpoll_timeout_control": nonpoll_timeout.to_dict(),
        "physical_takeover_live": {
            "status": "UNMEASURED",
            "reason": (
                "headless live 9.2.2 has no physical HID user takeover event; "
                "Command-period takeover abort and compensating modifier release verified offline "
                "in SheepStation/core/src/mcp/control.rs and test_input_ux_contracts.py "
                "(and with macos-os-input/orca-computer on a visible Cocoa window via --mode cocoa-window-live)"
            ),
        },
    }


_COCOA_DECOY_SWIFT = r"""
import AppKit
import Foundation

final class DecoyDelegate: NSObject, NSApplicationDelegate {
    var win: NSWindow?
    func applicationDidFinishLaunching(_ notification: Notification) {
        let w = NSWindow(
            contentRect: NSRect(x: 90, y: 90, width: 300, height: 120),
            styleMask: [.titled, .closable],
            backing: .buffered,
            defer: false
        )
        w.title = "SheepStation Focus Decoy"
        w.makeKeyAndOrderFront(nil)
        self.win = w
        NSRunningApplication.current.activate(options: [.activateAllWindows, .activateIgnoringOtherApps])
        NSApplication.shared.activate(ignoringOtherApps: true)
        print("READY pid=\(ProcessInfo.processInfo.processIdentifier)")
        fflush(stdout)
    }
}

let app = NSApplication.shared
app.setActivationPolicy(.regular)
let delegate = DecoyDelegate()
app.delegate = delegate
app.run()
"""

def _rpc_set_input_lockout(client: RpcClient, enabled: bool) -> None:
    """Invoke RPC_METHOD_INPUT_LOCKOUT (sends empty REPLY+END+ACK frame)."""
    import struct
    frame = struct.pack(
        "!5i",
        RPC_MESSAGE_START,
        METHOD_INPUT_LOCKOUT,
        RPC_TYPE_INT32,
        1 if enabled else 0,
        RPC_MESSAGE_END,
    )
    client._stream.sendall(frame)
    marker = client._recv_i32()
    if marker == RPC_MESSAGE_ACK:
        return
    if marker == RPC_MESSAGE_REPLY:
        end_m = client._recv_i32()
        ack_m = client._recv_i32()
        if end_m != RPC_MESSAGE_END or ack_m != RPC_MESSAGE_ACK:
            raise RpcError(f"METHOD_INPUT_LOCKOUT bad empty reply markers: {end_m}, {ack_m}")
        return
    raise RpcError(f"METHOD_INPUT_LOCKOUT unexpected marker {marker}")


def _frontmost_pid_cocoa() -> int | None:
    cp = subprocess.run(
        [
            "osascript",
            "-e",
            'tell application "System Events" to get unix id of first process whose frontmost is true',
        ],
        capture_output=True,
        text=True,
        timeout=5.0,
    )
    if cp.returncode == 0 and cp.stdout.strip().isdigit():
        return int(cp.stdout.strip())
    return None


def _activate_pid_cocoa(pid: int) -> None:
    cp = subprocess.run(
        [
            "osascript",
            "-e",
            f'tell application "System Events" to set frontmost of first process whose unix id is {int(pid)} to true',
        ],
        capture_output=True,
        text=True,
        timeout=10.0,
    )
    if cp.returncode != 0:
        raise RuntimeError(f"osascript activate pid:{pid} failed: {cp.stdout}{cp.stderr}")


class RpcEventRecorder:
    """Dedicated subscribed RPC client recording reverse-pushed ConsoleEvents."""

    def __init__(self, socket_path: Path) -> None:
        self._client = RpcClient.connect(socket_path, timeout=5.0)
        self._client.subscribe_events()
        self._client._stream.settimeout(0.25)
        self._cond = threading.Condition()
        self._events: list[dict[str, Any]] = []
        self._stop = threading.Event()
        self._error: str | None = None
        self._thread = threading.Thread(target=self._loop, name="rpc-event-recorder", daemon=True)
        self._thread.start()

    def _loop(self) -> None:
        while not self._stop.is_set():
            try:
                evt = self._client.read_event()
            except RpcTimeoutError:
                continue
            except Exception as exc:
                if not self._stop.is_set():
                    with self._cond:
                        self._error = f"{type(exc).__name__}: {exc}"
                        self._cond.notify_all()
                break
            with self._cond:
                self._events.append(evt)
                self._cond.notify_all()

    def mark(self) -> int:
        with self._cond:
            return len(self._events)

    def wait_for(
        self,
        predicate: Callable[[dict[str, Any]], bool],
        *,
        since: int = 0,
        timeout: float = 5.0,
    ) -> dict[str, Any] | None:
        deadline = time.monotonic() + timeout
        with self._cond:
            while True:
                for evt in self._events[since:]:
                    if predicate(evt):
                        return evt
                rem = deadline - time.monotonic()
                if rem <= 0:
                    return None
                self._cond.wait(timeout=min(0.1, rem))

    def has_user_input_since(self, mark: int) -> bool:
        with self._cond:
            return any(e.get("event") == "user_input_observed" for e in self._events[mark:])

    def snapshot(self) -> list[dict[str, Any]]:
        with self._cond:
            return list(self._events)

    def close(self) -> None:
        self._stop.set()
        try:
            self._client.close()
        except OSError:
            pass
        self._thread.join(timeout=2.0)


def _compile_swift_helper(work: Path, name: str, source: str) -> Path:
    src = work / f"{name}.swift"
    exe = work / name
    src.write_text(source, encoding="utf-8")
    cp = subprocess.run(
        ["swiftc", "-framework", "AppKit", str(src), "-o", str(exe)],
        capture_output=True,
        text=True,
        timeout=60,
    )
    if cp.returncode != 0:
        raise RuntimeError(f"swiftc failed compiling {name}: {cp.stdout}{cp.stderr}")
    return exe


def _read_line_with_timeout(stream: Any, *, timeout: float = 10.0) -> str:
    """Read one newline-terminated line from a pipe with a bounded select() timeout.

    Reads from `stream.fileno()` via `select.select` so a stalled helper emitting no
    output or partial output without a trailing newline raises `TimeoutError` instead
    of blocking indefinitely in `readline()`.
    """
    if stream is None:
        return ""
    fd = stream.fileno()
    deadline = time.monotonic() + max(0.0, float(timeout))
    buf = bytearray()
    while True:
        rem = deadline - time.monotonic()
        if rem <= 0:
            raise TimeoutError(
                f"timed out after {timeout:.1f}s waiting for line from helper stdout"
            )
        ready, _, _ = select.select([fd], [], [], rem)
        if not ready:
            raise TimeoutError(
                f"timed out after {timeout:.1f}s waiting for line from helper stdout"
            )
        chunk = os.read(fd, 1)
        if not chunk:
            break
        buf.extend(chunk)
        if chunk == b"\n":
            break
    return buf.decode("utf-8", errors="replace")


def _terminate_pid_only(proc: subprocess.Popen[str] | None) -> None:
    """Terminate ONLY our own launched helper PID; never kill by process name."""
    if proc is None:
        return
    if proc.poll() is None:
        try:
            proc.terminate()
            proc.wait(timeout=5.0)
        except (OSError, subprocess.TimeoutExpired):
            try:
                proc.kill()
                proc.wait(timeout=3.0)
            except (OSError, subprocess.TimeoutExpired):
                pass


def _orca_computer_json(args: list[str], *, timeout: float = 15.0) -> dict[str, Any]:
    orca_bin = os.environ.get("ORCA_CLI_COMMAND") or "orca"
    cp = subprocess.run(
        [orca_bin, "computer", *args, "--json"],
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    if cp.returncode != 0:
        raise RuntimeError(
            f"orca computer {' '.join(args)} failed (rc={cp.returncode}): {cp.stdout}{cp.stderr}"
        )
    try:
        data = json.loads(cp.stdout)
    except ValueError as exc:
        raise RuntimeError(f"orca computer returned non-JSON: {cp.stdout!r}") from exc
    if not data.get("ok"):
        raise RuntimeError(f"orca computer {' '.join(args)} error: {data}")
    return data


def _wait_for_capture_event(
    guest,
    *,
    since_count: int,
    state: str,
    source: str | None = None,
    timeout: float = 5.0,
) -> dict[str, str] | None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        events = parse_mouse_capture_events(guest.log_text())
        for ev in events[since_count:]:
            if ev["state"] == state and (source is None or ev["source"] == source):
                return ev
        time.sleep(0.05)
    return None


def _run_cocoa_window_live(guest, console, root: Path) -> dict[str, Any]:
    """Run real visible-window macOS Cocoa focus-steal and OS-level takeover mid-Cmd-. checks.

    Explicitly tags all OS-injected AppKit/HID events as `macos-os-input/*` (synthetic OS
    events, never claimed equivalent to a human hand on a physical USB mouse/keyboard),
    targets ONLY our launched emulator PID and our dedicated temporary decoy window PID,
    never captures full-screen screenshots, and restores mouse capture + input lockout in
    a guaranteed `finally` block.
    """
    emu_pid = int(guest.lease_identity.emulator_pid)
    rpc_sock = rpc_mod.socket_path_from_log(guest.log_text())
    if rpc_sock is None:
        raise RuntimeError("could not resolve RPC socket path from boot.log")

    helper_dir = root / "cocoa-helpers"
    helper_dir.mkdir(exist_ok=True)
    decoy_bin = _compile_swift_helper(helper_dir, "focus-decoy", _COCOA_DECOY_SWIFT)
    prior_frontmost_pid = _frontmost_pid_cocoa()

    def _activate_emu() -> None:
        try:
            console._rpc.invoke_optional_string_get_string(METHOD_RAISE_WINDOW, "")
        except Exception:
            pass
        _activate_pid_cocoa(emu_pid)

    _launch_app_from_testout(guest, console, root, "InputUx", "launch-cocoa-window-live")
    _wait_for_app_window(
        guest, console, expected_owner=APP_NAME, window_title_contains="CmdPeriodProbe",
        expect_dialog=False, timeout=30.0,
    )

    # Confirm the emulator has a real visible Cocoa window via orca computer list-windows.
    win_listing = _orca_computer_json(["list-windows", "--app", f"pid:{emu_pid}"])
    windows = (win_listing.get("result") or {}).get("windows") or []
    if not windows:
        raise RuntimeError(f"no visible Cocoa window reported for emulator pid:{emu_pid}: {win_listing}")
    target_window_id = str(windows[0].get("id") or "")

    recorder = RpcEventRecorder(rpc_sock)
    decoy_proc: subprocess.Popen[str] | None = None
    try:
        # Focus the visible SheepShaver SDL3 window and release NS_INPUT_LOCKOUT strictly
        # inside this guarded try/finally block.
        mark_focus_in = recorder.mark()
        _activate_emu()
        focus_in_evt = recorder.wait_for(
            lambda e: e.get("event") == "focus_changed" and e.get("focused") is True,
            since=0,
            timeout=5.0,
        )
        if focus_in_evt is None:
            raise RuntimeError(
                f"emulator pid:{emu_pid} did not emit focus_changed(focused=true) after activation "
                f"(events={recorder.snapshot()})"
            )

        _rpc_set_input_lockout(console._rpc, False)
        time.sleep(0.15)

        # ---- Phase 1: Real Cocoa focus-steal while InputUxProbe holds relative capture ----
        cap_before = len(parse_mouse_capture_events(guest.log_text()))
        console._rpc.invoke_int32(METHOD_MOUSE_GRAB, 1)
        grab_on_ev = _wait_for_capture_event(
            guest, since_count=cap_before, state="ON", source="rpc", timeout=5.0
        )
        if grab_on_ev is None:
            raise RuntimeError(
                "SDL3 did not log [input] mouse capture=ON source=rpc "
                f"(events={parse_mouse_capture_events(guest.log_text())})"
            )
        pre_steal_burst = _send_relative_burst(console, steps=4, dx=10, dy=6)

        # Steal macOS Cocoa focus to our dedicated temporary harmless decoy window PID.
        mark_steal = recorder.mark()
        cap_before_steal = len(parse_mouse_capture_events(guest.log_text()))
        decoy_proc = subprocess.Popen(
            [str(decoy_bin)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            ready_line = _read_line_with_timeout(decoy_proc.stdout, timeout=10.0).strip()
        except TimeoutError as exc:
            _terminate_pid_only(decoy_proc)
            decoy_proc = None
            raise RuntimeError(
                f"dedicated focus decoy timed out waiting for READY: {exc}"
            ) from exc
        if not ready_line.startswith("READY pid="):
            raise RuntimeError(f"dedicated focus decoy failed to launch: {ready_line!r}")
        _activate_pid_cocoa(decoy_proc.pid)

        focus_lost_evt = recorder.wait_for(
            lambda e: e.get("event") == "focus_changed" and e.get("focused") is False,
            since=mark_steal,
            timeout=6.0,
        )
        focus_lost_ungrab = _wait_for_capture_event(
            guest, since_count=cap_before_steal, state="OFF", source="focus-lost", timeout=6.0
        )

        # Capture refocus mark BEFORE terminating decoy because macOS may restore focus to
        # SheepShaver immediately when the decoy window closes.
        cap_after_ungrab = len(parse_mouse_capture_events(guest.log_text()))
        mark_refocus = recorder.mark()
        _terminate_pid_only(decoy_proc)
        decoy_proc = None
        time.sleep(0.25)

        _activate_emu()
        refocus_evt = recorder.wait_for(
            lambda e: e.get("event") == "focus_changed" and e.get("focused") is True,
            since=mark_refocus,
            timeout=5.0,
        )
        time.sleep(0.5)
        regrab_events_on_refocus = [
            ev for ev in parse_mouse_capture_events(guest.log_text())[cap_after_ungrab:]
            if ev["state"] == "ON"
        ]

        # Confirm explicit re-engagement still works, then cleanly release capture.
        cap_before_regrab = len(parse_mouse_capture_events(guest.log_text()))
        console._rpc.invoke_int32(METHOD_MOUSE_GRAB, 1)
        explicit_regrab_ev = _wait_for_capture_event(
            guest, since_count=cap_before_regrab, state="ON", source="rpc", timeout=5.0
        )
        cap_before_release = len(parse_mouse_capture_events(guest.log_text()))
        console._rpc.invoke_int32(METHOD_MOUSE_GRAB, 0)
        final_release_ev = _wait_for_capture_event(
            guest, since_count=cap_before_release, state="OFF", source="rpc", timeout=5.0
        )

        focus_steal_obs: dict[str, Any] = {
            "input_provenance": COCOA_DECOY_PROVENANCE,
            "provenance_note": (
                "synthetic macOS AppKit activation of dedicated temporary decoy NSWindow "
                "(not a human hand on a physical USB mouse/keyboard)"
            ),
            "emu_pid": emu_pid,
            "window_id": target_window_id,
            "focus_in_event": focus_in_evt,
            "initial_grab_on": grab_on_ev is not None,
            "pre_steal_relative_burst": pre_steal_burst,
            "focus_lost_event": focus_lost_evt,
            "focus_lost_ungrab": focus_lost_ungrab is not None,
            "refocus_event": refocus_evt,
            "regrab_count_after_refocus": len(regrab_events_on_refocus),
            "explicit_regrab_on": explicit_regrab_ev is not None,
            "final_capture_released": final_release_ev is not None,
            "capture_transitions": parse_mouse_capture_events(guest.log_text()),
        }

        # ---- Phase 2: Real OS-level takeover mid-Cmd-. via orca-computer ----
        def _read_owner() -> str:
            try:
                snap = _rpc_snapshot(console, ownership="foreground-v1")
                return snapshot_owner_name(snap)
            except (RpcError, RpcTimeoutError, RpcUnavailableError, TimeoutError, ValueError, RuntimeError):
                return ""

        def _is_dialog_gone() -> bool:
            try:
                snap = _rpc_snapshot(console, ownership="foreground-v1")
                front = snap.front_window()
                return front is not None and not front.is_dialog and "cmdperiodprobe" in front.title.lower()
            except (RpcError, RpcTimeoutError, RpcUnavailableError, TimeoutError):
                return False

        def _run_mid_chord_takeover(tag: str) -> tuple[CancelResult, dict[str, Any] | None, dict[str, Any]]:
            _activate_emu()
            time.sleep(0.15)
            mark_ui = recorder.mark()
            inject_out: dict[str, Any] = {}
            inject_thread: list[threading.Thread] = []

            def _inject_os_key() -> None:
                try:
                    cmd = ["press-key", "--app", f"pid:{emu_pid}", "--key", "x", "--no-screenshot"]
                    if target_window_id:
                        cmd.extend(["--window-id", target_window_id])
                    inject_out["orca_reply"] = _orca_computer_json(cmd, timeout=10.0)
                except Exception as exc:
                    inject_out["error"] = f"{type(exc).__name__}: {exc}"

            def _hooked_send_key(code: int, down: int) -> None:
                console._rpc.input_key(code, down)
                if code == MAC_KEY_COMMAND and down == 1 and not inject_thread:
                    t = threading.Thread(target=_inject_os_key, name=f"os-takeover-{tag}", daemon=True)
                    inject_thread.append(t)
                    t.start()

            res = send_command_period_cancel(
                send_key=_hooked_send_key,
                read_foreground_owner=_read_owner,
                check_canceled=_is_dialog_gone,
                expected_owner=APP_NAME,
                timeout_s=2.0,
                hold_s=1.8,
                takeover_check=lambda: recorder.has_user_input_since(mark_ui),
            )
            if inject_thread:
                inject_thread[0].join(timeout=10.0)
            ui_evt = recorder.wait_for(
                lambda e: e.get("event") == "user_input_observed",
                since=mark_ui,
                timeout=1.0,
            )
            return res, ui_evt, inject_out

        # 2a. Open responsive blocked dialog ('r'), start authorized Cmd-., inject OS-level key
        #     mid-chord via orca-computer -> must TAKEOVER_ABORT with compensating Command up.
        console.key("r")
        _wait_for_app_window(
            guest, console, expected_owner=APP_NAME, expect_dialog=True, timeout=15.0
        )
        dlg_takeover, dlg_ui_evt, dlg_inject = _run_mid_chord_takeover("dialog")
        time.sleep(0.2)

        # Proof before any second Cmd-. runs: sending plain Period ('.') must NOT cancel the
        # dialog (if Command were stuck down, plain Period would be read as Command-period!).
        console._rpc.input_key(MAC_KEY_PERIOD, 1)
        time.sleep(0.05)
        console._rpc.input_key(MAC_KEY_PERIOD, 0)
        time.sleep(0.35)
        snap_after_plain_period = _rpc_snapshot(console, ownership="foreground-v1")
        front_after_period = snap_after_plain_period.front_window()
        plain_period_kept_dialog_open = bool(
            front_after_period is not None and front_after_period.is_dialog
        )

        # Now cancel the responsive dialog cleanly with an uninterrupted authorized Cmd-.
        _rpc_set_input_lockout(console._rpc, True)
        time.sleep(0.1)
        responsive = send_command_period_cancel(
            send_key=lambda code, down: console._rpc.input_key(code, down),
            read_foreground_owner=_read_owner,
            check_canceled=_is_dialog_gone,
            expected_owner=APP_NAME,
            timeout_s=6.0,
        )
        if responsive.status != "CANCELED":
            raise RuntimeError(f"clean post-takeover responsive cancel failed: {responsive}")
        time.sleep(0.25)

        # 2b. Second mid-chord OS-level takeover on main CmdPeriodProbe window followed
        #     IMMEDIATELY by unmodified plain key 'k' (zero intervening Cmd-.!) so guest
        #     GetKeys + EventRecord.modifiers directly certify zero stuck Command modifier.
        _rpc_set_input_lockout(console._rpc, False)
        time.sleep(0.1)
        main_takeover, main_ui_evt, main_inject = _run_mid_chord_takeover("main")
        _rpc_set_input_lockout(console._rpc, True)
        time.sleep(0.25)
        console.key("k")
        time.sleep(0.25)
        console.key("q")

        takeover_obs: dict[str, Any] = {
            "input_provenance": MACOS_OS_INPUT_PROVENANCE,
            "provenance_note": (
                "synthetic OS-level keyboard event injected via `orca computer press-key` "
                "(not a human hand on a physical USB keyboard)"
            ),
            "dialog_takeover": dlg_takeover.to_dict(),
            "dialog_user_input_event": dlg_ui_evt,
            "dialog_os_inject": dlg_inject,
            "plain_period_kept_dialog_open": plain_period_kept_dialog_open,
            "responsive_cancel": responsive.to_dict(),
            "main_window_takeover": main_takeover.to_dict(),
            "main_window_user_input_event": main_ui_evt,
            "main_window_os_inject": main_inject,
        }

        return {
            "input_provenance": MACOS_OS_INPUT_PROVENANCE,
            "focus_steal": focus_steal_obs,
            "takeover_mid_cmd_period": takeover_obs,
            "recorded_rpc_events": recorder.snapshot(),
        }
    finally:
        _terminate_pid_only(decoy_proc)
        try:
            console._rpc.invoke_int32(METHOD_MOUSE_GRAB, 0)
        except Exception:
            pass
        try:
            console.mouse_rel_mode(False)
        except Exception:
            pass
        try:
            _rpc_set_input_lockout(console._rpc, True)
        except Exception:
            pass
        if prior_frontmost_pid is not None and prior_frontmost_pid != emu_pid:
            try:
                _activate_pid_cocoa(prior_frontmost_pid)
            except Exception:
                pass
        recorder.close()


def _await_return_to_finder(guest, console, artifacts: Path, timeout: float = 60.0):
    driver = _make_driver(guest, console, artifacts)
    return driver.wait_for(
        finder_ui.is_finder_owner,
        timeout=timeout,
        snapshot_timeout=15.0,
        step="probe returned to Finder",
    )


def _shutdown_from_finder(guest, console) -> tuple[str, dict[str, Any]]:
    runner = guest.runner
    snap = waits.wait_for_snapshot(
        guest.snapshot, hilite.finder_authenticated, step="authenticated Finder before Shut Down",
        timeout=60, snapshot_timeout=15.0, lease=runner, alive=runner.is_running,
        capture_bundle_on_failure=False,
    )
    y = hilite.special_item_y(snap, ("Shut Down", "Shut Down "))
    tail = shutdown_wait.LogTail(guest.boot_log)
    try:
        console.menu_select(230, 270, y)
    except session.LifecycleLeaseExited:
        pass
    progress = shutdown_wait.wait_for_shutdown(
        poll=shutdown_wait.popen_poll(runner.proc),
        read_log=tail.read,
        policy=shutdown_wait.WaitPolicy.for_base(60),
    )
    exit_code = runner.wait(60)
    if exit_code != 0:
        raise RuntimeError(f"guest Shut Down exited {exit_code}")
    final = runner.read_scored_boot_log()
    return final, {
        "exit_code": exit_code,
        "wait": progress.to_dict(),
        "slot_outcome": runner.slot_outcome(),
        "powerdown": POWERDOWN in final,
    }


def run(args: argparse.Namespace) -> int:
    root = args.artifact_dir.resolve()
    try:
        root.mkdir(mode=0o700, parents=True)
    except FileExistsError:
        print(f"E2E-INPUT-UX-922 ({args.mode}): FATAL-HARNESS artifact dir exists ({root})")
        return 4

    source = args.system.resolve(strict=True)
    probe = args.probe.resolve(strict=True)
    bg_probe = args.bg_probe.resolve(strict=True) if args.mode == "alert-capture" else None
    nonce = secrets.token_hex(10)
    result: dict[str, Any] = {
        "verdict": "UNMEASURED",
        "mode": args.mode,
        "hardcursor": bool(args.hardcursor),
        "profile": PROFILE,
        "rtc_epoch": RTC_EPOCH_PIN,
        "source": str(source),
        "probe": str(probe),
        "probe_sha256": session.file_sha256(probe),
        "nonce": nonce,
    }

    try:
        with ExitStack() as stack:
            medium = session.clone_disk(source, root / "system.dsk").resolve()
            session.apply_su_schedule("off", source, medium, result)
            result["binary_sha256"] = session.file_sha256(session.EMULATOR)

            guest_probe_mode = (
                "cmd-period-cancel" if args.mode == "cocoa-window-live" else args.mode
            )
            plan_text = f"mode={guest_probe_mode}\nnonce={nonce}\n"
            exchange = build_testout_with_probes(root, probe, plan_text, bg_probe=bg_probe)

            def make_runner(*params, **kwargs):
                runner = session.SlotRunner(*params, **kwargs)
                runner.scored_log_files = stack
                runner.label = f"i205-{args.mode}-{secrets.token_hex(6)}"
                return runner

            emu_args: list[str] = ["--fastappletalk", "false", "--noclipboard", "true"]
            if args.hardcursor:
                emu_args.extend(["--hardcursor", "true"])

            guest = session.GuestSession(
                medium,
                root / "ui",
                profile=PROFILE,
                runner_factory=make_runner,
                extra_env={
                    "NS_UI_AUTH": "1",
                    "NS_UI_PROCESS_CENSUS": "1",
                    "NS_UI_PROCESS_CENSUS_GUEST_FULL": "1",
                    "NS_INPUT_LOCKOUT": "1",
                    "NS_M18_SDL_CURSOR_TRACE": "1",
                    "NS_NVRAM_NATIVE_WIRE": "0",
                    "NS_RTC_EPOCH": RTC_EPOCH_PIN,
                    "NS_M18_DISK_CLASSIC": "1",
                    "NS_M18_DISK_CLASSIC_DELAY": "2",
                    "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
                },
                foreground_qualified=True,
                # Keep physical-input and latency trials free of observer traffic.
                finder_shadow=False,
                native=native_nvram.launch_inputs("off"),
                timeout=args.boot_timeout or 600,
                emulator_args=tuple(emu_args),
            )
            stack.callback(guest.close)
            try:
                guest.start()
            except (session.BootAdmissionError, session.LifecycleLeaseNotPublished) as exc:
                raise Unavailable(f"no owned guest slot admitted: {exc}") from exc

            result["lease"] = guest.lease_identity.to_dict()
            _, provenance, _launch = journey.validate_provenance(guest)
            result["provenance"] = provenance

            try:
                if not drive._await_ready(guest.runner, args.ready_timeout):
                    raise RuntimeError("initial Finder READY missing")
                console = guest.attach_console()

                if args.mode == "alert-capture":
                    live_obs = _run_alert_capture_live(guest, console, root)
                elif args.mode == "cursor-latency":
                    live_obs = _run_cursor_latency_live(
                        guest, console, root, hardcursor=bool(args.hardcursor)
                    )
                elif args.mode == "cmd-period-cancel":
                    live_obs = _run_cmd_period_cancel_live(guest, console, root)
                elif args.mode == "cocoa-window-live":
                    live_obs = _run_cocoa_window_live(guest, console, root)
                else:
                    console, live_obs = _run_kbd_restart_207_live(
                        guest, console, root, ready_timeout=args.ready_timeout
                    )

                snap_done = _await_return_to_finder(guest, console, root, timeout=60.0)
                final_log, shutdown_info = _shutdown_from_finder(guest, console)
                dserr_v = failure_bundle.analyze_dserr(final_log, snapshot=snap_done)
                if dserr_v.status != "clean":
                    raise RuntimeError(f"guest DSErr not clean: {dserr_v.codes}")

                journal = read_testout_journal(exchange, root, journal_name="input_ux_journal.txt")
                (root / "input_ux_journal.txt").write_text(journal, encoding="utf-8")

                if args.mode == "alert-capture":
                    bg_journal = read_testout_journal(
                        exchange, root, journal_name="bg_dialog_journal.txt"
                    )
                    (root / "bg_dialog_journal.txt").write_text(bg_journal, encoding="utf-8")
                    scored = score_alert_capture_journals(journal, bg_journal)
                elif args.mode == "cursor-latency":
                    if "SUMMARY mode=cursor-latency done=1" not in journal:
                        raise RuntimeError("cursor-latency journal missing SUMMARY done=1")
                    scored = {"guest_journal_lines": journal.strip().splitlines()}
                elif args.mode == "cmd-period-cancel":
                    scored = score_cmd_period_journal(journal)
                elif args.mode == "cocoa-window-live":
                    scored = score_cocoa_window_live(
                        live_obs["focus_steal"],
                        live_obs["takeover_mid_cmd_period"],
                        journal,
                    )
                else:
                    scored = score_kbd_restart_207_journal(journal)

                guest.runner.copy_artifacts(root)
                result["binary_build_id"] = _binary_build_id(session.EMULATOR, root / "launch")
                result["bootLogReceipts"] = fast_path.receipts(
                    final_log, runner=f"input-ux-{args.mode}-922", best_effort_warning=True,
                )
                result["live"] = live_obs
                result["contract"] = scored
                result["dserr"] = asdict(dserr_v)
                result["shutdown"] = shutdown_info
                result["verdict"] = "PASS"
                (root / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n")
            except Exception:
                try:
                    guest.runner.copy_artifacts(root)
                except (OSError, session.LifecycleLeaseError) as exc:
                    result["artifact_refusal"] = str(exc)
                raise
    except (session.LifecycleLeaseError, CustodyError) as exc:
        result.update(verdict="FATAL-HARNESS", reason=str(exc))
    except (Unavailable, FileNotFoundError, native_nvram.Unavailable, session.CloneRefused) as exc:
        result.update(verdict="UNMEASURED", reason=str(exc))
    except Exception as exc:
        result.update(verdict="FAIL", reason=f"{type(exc).__name__}: {exc}")
    finally:
        drive.reactor_shutdown()
        if result["verdict"] != "PASS":
            (root / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n")

    shutdown_str = (
        result.get("shutdown", {}).get("wait", {}).get("outcome")
        or result.get("shutdown", {}).get("slot_outcome")
        or "none"
    )
    dserr_str = result.get("dserr", {}).get("status", "unmeasured")
    print(
        f"E2E-INPUT-UX-922 ({args.mode}): {result['verdict']} "
        f"shutdown={shutdown_str} dserr={dserr_str} {result.get('reason', '')} ({root})",
        flush=True,
    )
    return {"PASS": 0, "FAIL": 1, "UNMEASURED": 3, "FATAL-HARNESS": 4}[result["verdict"]]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--mode",
        choices=(
            "alert-capture",
            "cursor-latency",
            "cmd-period-cancel",
            "kbd-restart-207",
            "cocoa-window-live",
        ),
        required=True,
    )
    parser.add_argument("--system", type=Path, required=True)
    parser.add_argument("--probe", type=Path, default=DEFAULT_PROBE)
    parser.add_argument("--bg-probe", type=Path, default=DEFAULT_BG_PROBE)
    parser.add_argument("--hardcursor", action="store_true")
    parser.add_argument("--ready-timeout", type=int, default=480)
    parser.add_argument("--boot-timeout", type=int, default=0)
    parser.add_argument(
        "--artifact-dir",
        type=Path,
        default=session.E2E_DIR / "artifacts" / f"input-ux-{time.strftime('%Y%m%d-%H%M%S')}-{secrets.token_hex(4)}",
    )
    args = parser.parse_args(argv)
    try:
        prerequisites(args.system, args.probe, args.bg_probe, args.mode)
    except Unavailable as exc:
        print(f"E2E-INPUT-UX-922 ({args.mode}): UNMEASURED {exc}")
        return 3
    return run(args)


if __name__ == "__main__":
    raise SystemExit(main())
