"""Layer 1/2 shared Highlight-colour persistence driver and contracts (#2681 S4).

Extracted from ``run_hilite_persistence.py`` so ``sse2e/nvram_app.py`` and
``sse2e/nvram_reset_lane.py`` can subclass ``Run`` and reuse ``drive`` /
``judge`` / ``main`` without any ``sse2e -> run_*`` up-import.
"""
from __future__ import annotations

import argparse
import inspect
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import uuid
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import (
    bootvol,
    fast_path,
    native_nvram,
    newworld,
    session,
    shared_driver,
    shutdown_wait,
    uidump,
    vnc as vnc_driver,
)
from sse2e.acceptance_error import AcceptanceError
from sse2e.vnc import Vnc


READY = "[READY] desktop settled"
SYSV_922 = "[SYSV] osVersion=0x0922"
RESET_ACK = "[CUDA] authentic guest RESET acknowledged"
CUDA_UNWIND = "[CUDA] authentic guest RESET acknowledged; unwinding CPU"
NVRAM_RESTART_RETAINED = "[NVRAM-NATIVE-WIRE] RESTART reset to firmware phase; owner lock retained"
DEFAULT_STORE_WITNESS = "[NVRAM-NATIVE-WIRE] OWNER admitted"
POWERDOWN_ACK = "[CUDA] authentic guest POWERDOWN acknowledged"
SHEEP_RESTART = "guest requested RESTART"
FACTORY_LAVENDER = "ccccccccffff"
APPEARANCE = "Appearance"
HIGHLIGHT_TEXT = "Highlight"
DEFAULT_COLORS = ("Azul", "Purple", "Green")
DEFAULT_PERSIST = "Green"
MIN_FREE_GIB = 4.0
TAB_MIN_SIZE = (400, 250)
APPEARANCE_TAB_REL = (121, -15)
HIGHLIGHT_REL = (116, 59, 296, 79)
ROW_HEIGHT = 16.0
MENU_TOP_Y = 22
# Mac OS 9.2.2 Special menu items are 16 px tall (Restart 113..128, Shut Down 129..144).
# Aim at the lower half of Restart (124 = 140 - 16) so downward shortfall under the
# USB-HID +/-9 px slow-curve deadzone stays inside Restart rather than landing on Sleep (<=112).
SPECIAL_ROW_Y = {"Restart": 124, "Shut Down": 140}
SPECIAL_MEASURED_SHAPES = (
    [(7, "Sleep"), (8, "Restart"), (9, "Shut Down")],
    [(7, "Restart"), (8, "Shut Down")],
)
HIGHLIGHT_LABELS_922: tuple[str, ...] = (
    "Azul", "Bondi", "Green", "Plum", "Poppy", "Purple", "Teal", "Yellow", "Gray", "Other…",
)
OTHER_LABEL = "Other…"
BLACK_SPEC = "black"
BLACK_RGB = "000000000000"
PICKER_TITLE = "Color Picker"
PICKER_PANES: tuple[tuple[str, tuple[str, ...]], ...] = (
    ("HSV", ("Value:",)),
    ("HLS", ("Lightness:",)),
)
PICKER_ROW_PITCH = 59
PICKER_ROW_FIRST = 27
SWATCH_BLACK_MAX = 24


def finder_authenticated(snap: uidump.Snapshot) -> bool:
    menus = {menu.title for menu in snap.menu_bar.menus} if snap.menu_bar else set()
    return (
        snap.raw.get("sysVersion") == "9.2.2"
        and not snap.modal_active
        and "Special" in menus
        and snap.front_window() is not None
    )


def boot_volume_name(system_disk: Path) -> str:
    """Read the mounted Finder name from the private clone's HFS catalog."""
    verdict = bootvol.classify_boot_volume(str(system_disk))
    if (
        not verdict.is_hfs
        or verdict.system_version != "9.2.2"
        or not verdict.volume_name
        or "\x00" in verdict.volume_name
    ):
        raise AcceptanceError(
            "managed disk did not expose one qualified Mac OS 9.2.2 HFS volume name"
        )
    return verdict.volume_name


def _finder_shutdown_select(
    vnc,
    *,
    item_y: int,
    confirm,
    timeout: float = 90.0,
    settle: float = 15.0,
    menu_x: int = 247,
    visual_select=None,
) -> None:
    """Converge on a measured Finder shutdown/restart selection without another UIDUMP per retry."""
    attempts = 0
    deadline = time.monotonic() + timeout
    try:
        params = inspect.signature(vnc.menu_select).parameters
        supports_menu_kw = "menu_y" in params and "settle" in params
    except (AttributeError, TypeError, ValueError):
        supports_menu_kw = False
    while time.monotonic() < deadline:
        # Pre-park inside the 20 px menu bar (y=0..9) before opening Special so a long
        # move from Desktop/Control Panels converges inside Special despite USB-HID +/-9 px damping.
        if hasattr(vnc, "move"):
            vnc.move(menu_x, 0, settle=2.0 if visual_select is not None else 1.5)
        did_visual = False
        if visual_select is not None:
            outcome = visual_select()
            if outcome == "done" or outcome is True:
                did_visual = True
            elif outcome == "retry":
                if confirm():
                    if attempts > 1:
                        print(f"Finder Shut Down took effect on selection {attempts}", flush=True)
                    return
                rem = deadline - time.monotonic()
                if rem <= 0:
                    break
                time.sleep(min(1.5, rem))
                continue
            else:
                visual_select = None
        if not did_visual:
            if supports_menu_kw:
                vnc.menu_select(menu_x, 260, item_y, menu_y=4, settle=1.2)
            else:
                vnc.menu_select(menu_x, 260, item_y)
        attempts += 1
        settle_until = min(time.monotonic() + settle, deadline)
        while True:
            if confirm():
                if attempts > 1:
                    print(f"Finder Shut Down took effect on selection {attempts}", flush=True)
                return
            if time.monotonic() >= settle_until:
                break
            time.sleep(0.05)
    raise AcceptanceError(
        f"Finder Shut Down never took effect after {attempts} selection(s) in {timeout:.0f}s"
    )


finder_shutdown_select = _finder_shutdown_select


def _default_product_boot_command(
    disk: Path, profile: str, label: str, timeout: int, ui_dir: Path,
) -> list[str]:
    cmd = [
        str(session.SHEEP),
        "boot",
        "--system",
        str(disk),
        "--profile",
        profile,
        "--label",
        label,
        "--timeout",
        str(timeout),
        "--env",
        "NS_UI_AUTH=1",
        "--env",
        f"NS_UI_DUMP_DIR={ui_dir}",
        "--env",
        "NS_UI_FOREGROUND_SNAPSHOT=1",
        "--env",
        "NS_INPUT_LOCKOUT=1",
    ]
    console_env: dict[str, str] = {}
    session.apply_console_transport_env(console_env)
    for k, v in console_env.items():
        cmd += ["--env", f"{k}={v}"]
    return cmd


def _default_selected_profile(disk: Path) -> str | None:
    query_env = os.environ.copy()
    query_env.pop("NS_SLOT_BINARY", None)
    command = [str(session.SHEEP), "boot", "--system", str(disk), "--dry-run"]
    proc = subprocess.run(command, cwd=session.REPO, capture_output=True, text=True, env=query_env)
    matches = re.findall(r"^sheep boot — profile (\S+)", proc.stdout + proc.stderr, re.M)
    if proc.returncode == 0 and len(matches) == 1:
        return matches[0]
    return None


def _default_retain_work(
    work: Path, clone: Path, rundir: Path | None, keep: Path | None,
) -> dict | None:
    if keep is None:
        return None
    keep.mkdir(parents=True, exist_ok=True)
    kept_clone = keep / "target.dsk"
    shutil.move(str(clone), str(kept_clone))
    kept_home = None
    if rundir is not None and rundir.exists():
        kept_home = keep / "home"
        shutil.copytree(rundir, kept_home, symlinks=True)
    return {"clone": str(kept_clone), "home": str(kept_home) if kept_home else None}


def _default_recover_finder_desktop(
    vnc: Vnc, ui: Path, artifacts: Path, proc, *, attempts: int = 12, sleep=None, **_kw,
) -> uidump.Snapshot | None:
    sleep = time.sleep if sleep is None else sleep
    last = None
    for _ in range(attempts):
        if proc is not None and proc.poll() is not None:
            raise RuntimeError("emulator exited while recovering Finder Desktop")
        snap = uidump.snapshot(ui, timeout=5.0)
        last = snap
        front = snap.front_window()
        if (
            finder_authenticated(snap)
            and front is not None
            and (front.role == "desktop" or front.title == "Desktop")
            and not front.is_dialog
        ):
            return snap
        if (
            finder_authenticated(snap)
            and front is not None
            and front.active
            and front.visible
            and front.window_class == "document"
            and front.role != "desktop"
            and not front.suspect
            and bool(front.title)
        ):
            vnc.key("super-w")
        sleep(0.5)
    return last


def _default_quit_first_boot_assistant(*_args, **_kwargs) -> None:
    return None


_HOOKS: dict[str, object] = {
    "clone_disk": session.clone_disk,
    "selected_profile": _default_selected_profile,
    "retain_work": _default_retain_work,
    "vnc_port": session.vnc_port_from_log,
    "lease_emulator_pid": session.lease_emulator_pid_from_log,
    "product_boot_command": _default_product_boot_command,
    "finder_authenticated": finder_authenticated,
    "boot_volume_name": boot_volume_name,
    "recover_finder_desktop": _default_recover_finder_desktop,
    "quit_first_boot_assistant": _default_quit_first_boot_assistant,
    "fast_path_receipts": fast_path.receipts,
    "sheepshaver": lambda: session.SHEEPSHAVER,
    "repo": lambda: session.REPO,
}


def configure_hooks(**overrides: object) -> None:
    """Bind runner-level overrides (e.g., ``run_hilite_persistence``'s ``itc``/``vmr``)."""
    _HOOKS.update(overrides)


def rgb_hex(rgb: tuple[int, int, int] | None) -> str | None:
    if rgb is None:
        return None
    return "".join(f"{c:04x}" for c in rgb)


def dserr_hex(snap: uidump.Snapshot) -> str | None:
    sample = snap.raw.get("dserrCode") if isinstance(snap.raw, dict) else None
    if isinstance(sample, dict) and sample.get("status") == "readable":
        value = sample.get("valueHex")
        return value if isinstance(value, str) else None
    return None


def reading(snap: uidump.Snapshot, step: str, **extra) -> dict:
    front = snap.front_window()
    return {
        "step": step,
        "hiliteRGB": rgb_hex(snap.hilite_rgb),
        "dserr": dserr_hex(snap),
        "front": front.title if front is not None else None,
        "ticks": snap.raw.get("ticks"),
        "native_service": snap.raw.get("nvramService"),
        "wall": round(time.time(), 3),
        **extra,
    }


def dserr_error(value: str | None) -> bool:
    return value is not None and value not in ("0000", "ffff")


def parse_env(values: list[str] | None) -> list[str]:
    out: list[str] = []
    seen: set[str] = set()
    for value in values or []:
        key, sep, _ = value.partition("=")
        if not sep or not key or key in seen:
            raise argparse.ArgumentTypeError(f"--env must be a unique KEY=VALUE (got {value!r})")
        if key == "HOME":
            raise argparse.ArgumentTypeError("--env HOME is owned by this runner (--home)")
        seen.add(key)
        out.append(value)
    return out


def nvram_pass_fds(trailing: list[str]) -> tuple[int, ...]:
    if "--nvram-transition-fd" not in trailing:
        return ()
    index = trailing.index("--nvram-transition-fd")
    if index + 1 >= len(trailing) or not trailing[index + 1].isdigit():
        raise argparse.ArgumentTypeError("--nvram-transition-fd needs a numeric descriptor")
    fd = int(trailing[index + 1])
    # #84: keep the descriptor non-inheritable in the Python runner so only
    # explicit pass_fds= launches carry it to the child chain.
    try:
        os.set_inheritable(fd, False)
    except OSError:
        pass
    return (fd,)


def launch_command(
    disk: Path,
    profile: str,
    label: str,
    timeout: int,
    ui: Path,
    home: Path,
    extra_env: list[str],
    trailing: list[str],
) -> list[str]:
    command = _HOOKS["product_boot_command"](disk, profile, label, timeout, ui)  # type: ignore[operator]
    console_env: dict[str, str] = {}
    session.apply_console_transport_env(console_env)
    for k, v in console_env.items():
        if f"{k}={v}" not in command:
            command += ["--env", f"{k}={v}"]
    command += ["--env", f"HOME={home}"]
    for value in extra_env:
        command += ["--env", value]
    if trailing:
        command += ["--", "--", *trailing]
    return command


def free_gib(path: Path) -> float:
    usage = shutil.disk_usage(path)
    return usage.free / (1 << 30)


@dataclass
class HighlightPopup:
    item: uidump.Item
    selected: int
    count: int
    visible: bool
    labels: list[str] | None
    source: str

    def label(self, index: int) -> str:
        if self.labels is not None and 1 <= index <= len(self.labels):
            return self.labels[index - 1]
        return f"#{index}"


def _tab_control(front: uidump.Window) -> uidump.Rect | None:
    # Appearance has six user-pane containers sharing one rect (min=0, max=0) inside an outer
    # 1..6 tab control (#72, exposed once #371 raised kMaxWindowItems from 64 to 255). Match
    # only the user-pane containers so measured offsets stay anchored to the content pane and
    # unexpected multi-pane layouts still fail closed.
    rects = {
        (it.rect.left, it.rect.top, it.rect.right, it.rect.bottom)
        for it in front.items
        if it.type == "control"
        and it.live is not None
        and it.live.min == 0
        and it.live.max == 0
        and it.rect.right - it.rect.left >= TAB_MIN_SIZE[0]
        and it.rect.bottom - it.rect.top >= TAB_MIN_SIZE[1]
    }
    if len(rects) != 1:
        return None
    return uidump.Rect(*rects.pop())


def find_highlight_popup(snap: uidump.Snapshot) -> HighlightPopup | None:
    front = snap.front_window()
    if front is None or APPEARANCE not in front.title:
        return None
    labelled = [
        it
        for it in front.items
        if it.popup is not None and it.popup.available and HIGHLIGHT_TEXT in (it.text or "")
    ]
    if len(labelled) == 1:
        it = labelled[0]
        return HighlightPopup(
            it,
            it.popup.selected_index,
            len(it.popup.items),
            it.hidden is not True,
            [c.label for c in it.popup.items],
            "inventory",
        )
    tab = _tab_control(front)
    if tab is None:
        return None
    left, top = tab.left + HIGHLIGHT_REL[0], tab.top + HIGHLIGHT_REL[1]
    width, height = HIGHLIGHT_REL[2] - HIGHLIGHT_REL[0], HIGHLIGHT_REL[3] - HIGHLIGHT_REL[1]
    hits = [
        it
        for it in front.items
        # The engine reads this pop-up's menu, but it has no title for `labelled` to match.
        if it.type in ("control", "popupMenu")
        and it.live is not None
        and abs(it.rect.left - left) <= 3
        and abs(it.rect.top - top) <= 3
        and abs((it.rect.right - it.rect.left) - width) <= 3
        and abs((it.rect.bottom - it.rect.top) - height) <= 3
        and it.live.min == 1
        and isinstance(it.live.max, int)
        and it.live.max >= 2
        and isinstance(it.live.value, int)
    ]
    if len(hits) != 1:
        return None
    it = hits[0]
    if it.popup is not None and it.popup.available:
        labels = [c.label for c in it.popup.items]
    elif HIGHLIGHT_LABELS_922 and len(HIGHLIGHT_LABELS_922) == it.live.max:
        labels = list(HIGHLIGHT_LABELS_922)
    else:
        labels = None
    return HighlightPopup(it, it.live.value, it.live.max, it.live.visible is True, labels, "geometry")


def resolve_color(popup: HighlightPopup, spec: str) -> int:
    if spec.isdigit():
        index = int(spec)
    elif popup.labels is not None and spec in popup.labels:
        if popup.labels.count(spec) != 1:
            raise ValueError(f"{spec!r} is ambiguous in {popup.labels}")
        index = popup.labels.index(spec) + 1
    else:
        known = popup.labels if popup.labels is not None else "unknown (pass an index)"
        raise ValueError(f"{spec!r} is not a Highlight Color choice; labels: {known}")
    if not 1 <= index <= popup.count:
        raise ValueError(f"index {index} outside the popup's 1..{popup.count}")
    if popup.label(index) == OTHER_LABEL:
        raise ValueError("'Other…' opens the Color Picker, which this runner does not drive")
    return index


def is_black_spec(spec: str) -> bool:
    return spec.strip().lower() == BLACK_SPEC


def _same_row(a: uidump.Rect, b: uidump.Rect, tolerance: int = 4) -> bool:
    return abs(a.top - b.top) <= tolerance and abs(a.bottom - b.bottom) <= tolerance


def _on_screen(rect: uidump.Rect) -> bool:
    return 0 <= rect.left < 4096 and 0 <= rect.top < 4096


def picker_pane(win: uidump.Window) -> tuple[str, list[uidump.Item]] | None:
    statics = [it for it in win.items if it.type == "staticText" and _on_screen(it.rect)]
    edits = [it for it in win.items if it.type == "editText" and _on_screen(it.rect)]
    for name, labels in PICKER_PANES:
        fields = []
        for label in labels:
            owners = [it for it in statics if (it.text or "").strip() == label]
            if len(owners) != 1:
                break
            owner = owners[0].rect
            beside = [
                it
                for it in edits
                if _same_row(it.rect, owner) and 0 <= it.rect.left - owner.right <= 40
            ]
            if len(beside) != 1:
                break
            fields.append(beside[0])
        else:
            return name, fields
    return None


def picker_list_rows(win: uidump.Window) -> list[tuple[int, int]]:
    tall = [
        it
        for it in win.items
        if it.type == "userItem" and _on_screen(it.rect) and it.rect.bottom - it.rect.top >= 150
    ]
    if not tall:
        return []
    rect = min(tall, key=lambda it: it.rect.left).rect
    x = (rect.left + rect.right) // 2 - 8
    rows = []
    y = rect.top + PICKER_ROW_FIRST
    while y < rect.bottom - 10:
        rows.append((x, y))
        y += PICKER_ROW_PITCH
    return rows


def picker_new_swatch(win: uidump.Window) -> uidump.Rect | None:
    labels = [
        it
        for it in win.items
        if it.type == "staticText" and (it.text or "").strip() == "New:" and _on_screen(it.rect)
    ]
    if len(labels) != 1:
        return None
    label = labels[0].rect
    swatches = [
        it
        for it in win.items
        if it.type == "userItem"
        and _on_screen(it.rect)
        and it.rect.left >= label.right
        and it.rect.top <= label.bottom
        and it.rect.bottom >= label.top
    ]
    if len(swatches) != 1:
        return None
    return swatches[0].rect


def swatch_is_black(pixels: list[tuple[int, ...]]) -> bool:
    return bool(pixels) and all(max(p[:3]) <= SWATCH_BLACK_MAX for p in pixels)


def plan_popup_drag(
    selected: int, target: int, *, row_height: float, offset: float = 0.0,
) -> int:
    return round((target - selected) * row_height - offset)


def learn_offset(
    planned_dy: int, before_index: int, landed_index: int, row_height: float,
) -> float:
    return (landed_index - before_index) * row_height - planned_dy


def leg_verdict(
    chosen: str | None,
    initial: str | None,
    after: str | None,
    *,
    store_witness: bool | None = None,
) -> tuple[str, str]:
    if chosen is None or after is None:
        return "UNMEASURED", "missing reading"
    if chosen == initial:
        return (
            "UNMEASURED",
            f"chosen colour {chosen} equals the launch-1 initial colour, so persistence cannot be told from a reset",
        )
    if store_witness is False:
        if after == chosen and chosen == BLACK_RGB:
            return (
                "UNMEASURED",
                "read black == chosen black, but black is also the null-NVRAM read, so persistence cannot be told from a lost store: the --store-witness token is absent from this leg's boot log",
            )
        return (
            "UNMEASURED",
            "the --store-witness token is absent from this leg's boot log",
        )
    if after == chosen:
        if chosen == BLACK_RGB and store_witness is not True:
            return (
                "UNMEASURED",
                "read black == chosen black, but black is also the null-NVRAM read, so persistence cannot be told from a lost store: no --store-witness was given",
            )
        tail = " (store witness present)" if chosen == BLACK_RGB else ""
        return "PERSISTED", f"read {after} == chosen{tail}"
    return "REVERTED", f"read {after}, chosen {chosen}, initial {initial}"


def judge(result: dict, *, negative_control: bool = False) -> tuple[str, list[str]]:
    fail: list[str] = []
    unmeasured: list[str] = []
    colors = result.get("colors") or []
    if not colors:
        unmeasured.append("no colour selection was attempted")
    for entry in colors:
        if not entry.get("converged"):
            fail.append(f"colour {entry.get('spec')!r} did not converge: {entry.get('reason')}")
    rgbs = [entry.get("hiliteRGB") for entry in colors if entry.get("converged")]
    if len(rgbs) != len(set(rgbs)):
        fail.append(f"distinct colour names produced repeated RGB values: {rgbs}")
    for step in result.get("readings") or []:
        if dserr_error(step.get("dserr")):
            fail.append(f"DSErrCode {step['dserr']} at {step.get('step')}")
    want = "REVERTED" if negative_control else "PERSISTED"
    for leg in ("restart", "relaunch"):
        verdict = (result.get(leg) or {}).get("verdict", "UNMEASURED")
        if verdict == "UNMEASURED":
            unmeasured.append(f"{leg}: {(result.get(leg) or {}).get('reason', 'not reached')}")
        elif verdict != want:
            fail.append(f"{leg}: {verdict} (wanted {want}): {(result[leg]).get('reason')}")
    for problem in result.get("harness_errors") or []:
        unmeasured.append(problem)
    if fail:
        return "FAIL", fail + unmeasured
    if unmeasured:
        return "UNMEASURED", unmeasured
    return "PASS", []


def special_item_y(snap: uidump.Snapshot, labels: tuple[str, ...]) -> int:
    special = snap.menu_bar.menu("Special") if snap.menu_bar else None
    items = special.items if special else []
    hits = [item for item in items if item.text in labels]
    if len(hits) != 1 or not hits[0].enabled:
        raise GuestFailure(f"expected one enabled Special item in {labels}, found {hits}")
    shape = [(item.index, item.text.strip()) for item in items if item.index >= 7]
    if shape not in SPECIAL_MEASURED_SHAPES:
        raise GuestFailure(f"unmeasured Special menu shape {shape}; refusing a guessed row")
    return SPECIAL_ROW_Y[hits[0].text.strip()]


def restart_proof(old_log: str, launcher_text: str, old_rundir: Path) -> dict:
    exit_75 = any(
        f"RUNDIR={old_rundir} " in line and " EXIT=75 " in line
        for line in launcher_text.splitlines()
    )
    return {
        "guest_reset": session._has_reset_ack(old_log),
        "slot_exit_75": exit_75,
        "sheep_note": SHEEP_RESTART in launcher_text,
    }


def same_pid_restart_proof(
    full_text: str,
    gen0_offset: int,
    gen1_offset: int,
    initial_log: Path,
    current_log: Path,
    is_alive: bool,
) -> dict:
    gen0_text = full_text[gen0_offset:gen1_offset]
    gen1_text = full_text[gen1_offset:]
    return {
        "guest_reset": session._has_reset_ack(gen0_text),
        "in_process_unwind": session._find_reset_unwind(gen0_text) is not None,
        "same_boot_log": initial_log.resolve() == current_log.resolve(),
        "same_pid_live": is_alive,
        "post_reset_ready": READY in gen1_text and SYSV_922 in gen1_text,
    }


def newworld_kv(path: Path) -> dict[str, str]:
    return newworld.key_value_file(path)


class HarnessRefusal(RuntimeError):
    """Nothing was measured about the guest (space, launcher, lease): UNMEASURED."""


class GuestFailure(RuntimeError):
    """The guest did something other than the journey requires."""


class Run:
    """One runner invocation: owns the clone, HOME, step log and the current launch."""

    def __init__(
        self,
        args,
        artifacts: Path,
        clone: Path,
        home: Path,
        profile: str,
        observer=None,
    ):
        self.args = args
        self.artifacts = artifacts
        self.clone = clone
        self.home = home
        self.profile = profile
        self.observer = observer
        self.guard = None
        self.launch_label = None
        self.launch_start = None
        self.ui = artifacts / "ui"
        self.ui.mkdir(exist_ok=True)
        self.result: dict = {
            "system": str(args.system),
            "clone": str(clone),
            "home": str(home),
            "profile": profile,
            "negative_control": args.negative_control,
            "persist_color": args.persist_color,
            "readings": [],
            "colors": [],
            "launches": [],
            "harness_errors": [],
        }
        self.steps = (artifacts / "steps.jsonl").open("a")
        self.proc: subprocess.Popen | None = None
        self.reader = None
        self.boot_log: Path | None = None
        self.vnc: Any | None = None
        self.capture_n = 0
        self.screen_height = 480
        self._gen_offset = 0

    def is_same_pid_restart(self) -> bool:
        return True

    def log(self, event: str, **fields) -> None:
        record = {"event": event, "wall": round(time.time(), 3), **fields}
        self.steps.write(json.dumps(record, default=str) + "\n")
        self.steps.flush()
        print(
            f"HILITE-STEP: {event} " + " ".join(f"{k}={v}" for k, v in fields.items()),
            flush=True,
        )

    def alive(self) -> bool:
        return self.proc is not None and self.proc.poll() is None

    def snapshot(self, timeout: float = 5.0) -> uidump.Snapshot:
        if self.guard:
            self.guard.verify()
        snap = uidump.snapshot(self.ui, timeout=timeout)
        if self.guard:
            self.guard.verify()
        self.snapshot_cache = snap
        screen = snap.raw.get("screen") if isinstance(snap.raw, dict) else None
        if isinstance(screen, dict) and isinstance(screen.get("height"), int):
            self.screen_height = screen["height"]
        if self.vnc is not None:
            uidump.sync_guest_geometry(self.vnc, snap)
        return snap

    def capture(self, tag: str, snap: uidump.Snapshot | None = None) -> None:
        self.capture_n += 1
        stem = self.artifacts / f"{self.capture_n:02d}-{tag}"
        try:
            if snap is not None:
                stem.with_suffix(".uidump.json").write_text(json.dumps(snap.raw, indent=1) + "\n")
            if self.vnc is not None:
                self.vnc.capture(str(stem.with_suffix(".png")))
        except Exception as exc:
            self.log("capture-error", tag=tag, error=repr(exc))

    def read(self, step: str, **extra) -> dict:
        snap = self.snapshot(timeout=10.0)
        record = reading(snap, step, boot_log=str(self.boot_log), **extra)
        self.result["readings"].append(record)
        self.log("reading", **{k: record[k] for k in ("step", "hiliteRGB", "dserr", "front")})
        self.capture(step, snap)
        return record

    def launch(self, ordinal: str) -> None:
        free = free_gib(self.clone.parent)
        if free < self.args.min_free_gib:
            raise HarnessRefusal(
                f"only {free:.2f} GiB free (< {self.args.min_free_gib}); not booting"
            )
        self._gen_offset = 0
        label = f"hilite-{ordinal}-{uuid.uuid4().hex[:6]}"
        self.launch_label, self.launch_start = label, int(time.time())
        command = launch_command(
            self.clone,
            self.profile,
            label,
            self.args.boot_timeout,
            self.ui,
            self.home,
            self.args.env,
            self.args.emulator_args,
        )
        command = mark_test_boot(command)
        if self.args.admit:
            sheepshaver = _HOOKS["sheepshaver"]()  # type: ignore[operator]
            command = [
                str(sheepshaver / "tools" / "ns-boot-lock.sh"),
                "shared",
                "--purpose",
                f"#2681 hilite persistence {ordinal}",
                "--",
                *command,
            ]
        self.log("launch", ordinal=ordinal, free_gib=f"{free:.2f}", command=" ".join(command))
        launcher = self.observer.launch if self.observer else subprocess.Popen
        self.proc = launcher(
            command,
            cwd=_HOOKS["repo"](),  # type: ignore[operator]
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
            pass_fds=nvram_pass_fds(self.args.emulator_args),
            env={**os.environ, "PYTHONUNBUFFERED": "1"},
        )
        self.reader = session.OutputReader(self.proc)
        self.result["launches"].append({"ordinal": ordinal, "command": command})
        self.await_ready(ordinal, launch_timeout=self.args.launch_timeout)

    def await_ready(self, ordinal: str, *, launch_timeout: float) -> None:
        previous = self.boot_log
        if self.is_same_pid_restart() and ordinal == "restart":
            if previous is None:
                raise HarnessRefusal(
                    f"{ordinal}: same-pid restart requested but no prior boot log bound"
                )
            boot_log = previous
            self.boot_log = boot_log
            if self.result.get("launches"):
                self.result["launches"][-1].setdefault("boot_logs", []).append(str(boot_log))
            deadline = time.monotonic() + self.args.ready_timeout
            gen_offset = getattr(self, "_gen_offset", 0)
            ready_found = False
            while time.monotonic() < deadline and self.alive():
                if self.guard:
                    self.guard.verify()
                text = (
                    self.guard.read_text(boot_log, require_live=self.alive())
                    if self.guard
                    else boot_log.read_text(errors="replace")
                )
                slice_text = text[gen_offset:]
                if READY in slice_text and SYSV_922 in slice_text:
                    ready_found = True
                    break
                time.sleep(0.5)
            if not ready_found:
                raise GuestFailure(f"{ordinal}: no {READY} with {SYSV_922} in {boot_log}")
            self.log("ready", ordinal=ordinal, boot_log=boot_log)
            time.sleep(self.args.settle)
            if self.vnc is None:
                self.vnc = self._open_console(boot_log)
                if self.guard:
                    from sse2e.nvram_lane import GuardedVnc

                    self.vnc = GuardedVnc(self.vnc, self.guard)
            return

        if self.observer:
            self.guard = self.observer.bind(
                self.proc,
                self.launch_label,
                self.launch_start,
                previous.parent if previous else None,
                timeout=launch_timeout,
                vm_home=self._bind_vm_home(),
                previous_log=self._bind_previous_logs(previous),
                started_ms=self._bind_started_ms(),
            )
            boot_log = getattr(self.guard.identity, "boot_log_path", self.guard.identity.run_dir / "boot.log")
        else:
            boot_log = session.wait_for_launch(self.reader, self.proc, launch_timeout)
        if boot_log is None or (previous is not None and boot_log.resolve() == previous.resolve()):
            raise HarnessRefusal(f"{ordinal}: no new boot log from the launcher")
        self.boot_log = boot_log
        self.result["launches"][-1].setdefault("boot_logs", []).append(str(boot_log))
        text, ready = session.wait_for_text(
            boot_log, READY, self.args.ready_timeout, self.proc, guard=self.guard,
        )
        if ready is None or SYSV_922 not in text:
            raise GuestFailure(f"{ordinal}: no {READY} with {SYSV_922} in {boot_log}")
        self.log("ready", ordinal=ordinal, boot_log=boot_log)
        time.sleep(self.args.settle)
        if self.vnc is not None:
            self.vnc.close(shutdown_reactor=False)
        self.vnc = self._open_console(boot_log)
        if self.guard:
            from sse2e.nvram_lane import GuardedVnc

            self.vnc = GuardedVnc(self.vnc, self.guard)
        try:
            _HOOKS["quit_first_boot_assistant"](  # type: ignore[operator]
                self.vnc,
                self.ui,
                self.proc,
                boot_log,
                appearance_timeout=self.args.assistant_wait,
                required=False,
            )
        except Exception as exc:
            self.log("assistant", note=repr(exc))
        if ordinal == "boot":
            self.finder_desktop()

    def _open_console(self, boot_log: Path):
        if session.resolve_console_transport() != "vnc":
            return session.open_console_for_log(boot_log)
        return session.open_console_for_log(
            boot_log, legacy_port=_HOOKS["vnc_port"](boot_log),  # type: ignore[operator]
        )

    def finder_desktop(self) -> None:
        _HOOKS["recover_finder_desktop"](  # type: ignore[operator]
            self.vnc,
            self.ui,
            self.artifacts,
            self.proc,
            attempts=40,
            # Avoid 1.50 s (90 ticks = 3x Control Strip Extension's 30-tick poll) phase-lock.
            sleep=lambda _seconds: time.sleep(1.37),
        )

    def _bind_vm_home(self) -> Path | None:
        return None

    def _bind_previous_logs(self, previous: Path | None) -> tuple[Path, ...]:
        return (previous,) if previous is not None else ()

    def _bind_started_ms(self) -> int | None:
        return None

    _wait_wrapper_before_term: bool = False

    def stop_own_launch(self) -> None:
        wrapper = ""
        if (getattr(self, "guard", None) is not None
                and hasattr(self.guard.identity, "vm_home")):
            try:
                self.guard.verify()
                emu_pid = self.guard.identity.emulator_pid
                wrapper_pid = self.guard.identity.wrapper_pid
                wrapper = str(wrapper_pid)
                try:
                    os.kill(emu_pid, signal.SIGTERM)
                    self.log("stop-own-direct-emulator", pid=emu_pid)
                except ProcessLookupError:
                    wrapper_pid = 0
                if wrapper_pid and self._wait_wrapper_before_term:
                    deadline = time.monotonic() + 10.0
                    while time.monotonic() < deadline and self.proc.poll() is None:
                        try:
                            processes = session._host_processes()
                            proc_info = processes.get(wrapper_pid)
                            if proc_info is None or session._is_lease_exiting(proc_info):
                                break
                        except session.HostExclusiveError:
                            try:
                                os.kill(wrapper_pid, 0)
                            except (ProcessLookupError, PermissionError):
                                break
                        time.sleep(0.05)
            except session.LifecycleLeaseError as exc:
                self.log("stop-own-direct-refused", error=str(exc))
        else:
            lease = self.boot_log.parent.parent.parent / "lease" if self.boot_log else None
            fields = newworld_kv(lease) if lease is not None and lease.exists() else {}
            same = (
                self.boot_log is not None
                and fields.get("rundir") == str(self.boot_log.parent)
                and "end" not in fields
            )
            wrapper = fields.get("wrapper_pid", "")
            if same and wrapper.isdigit() and int(wrapper) > 1:
                wrapper_pid = int(wrapper)
                try:
                    os.kill(wrapper_pid, signal.SIGTERM)
                    self.log("stop-own-slot-wrapper", pid=wrapper)
                except ProcessLookupError:
                    wrapper_pid = 0
                # Optionally let the signaled wrapper exit while its direct parent
                # (`self.proc`, e.g. SheepStation under LaunchCustody) is still alive so it
                # does not reparent to PID 1 while Monitors verify ancestry.
                if wrapper_pid and self._wait_wrapper_before_term:
                    deadline = time.monotonic() + 10.0
                    while time.monotonic() < deadline and self.proc.poll() is None:
                        try:
                            os.kill(wrapper_pid, 0)
                        except (ProcessLookupError, PermissionError):
                            break
                        time.sleep(0.05)
        self.proc.terminate()
        try:
            self.proc.wait(timeout=90)
        except subprocess.TimeoutExpired:
            self.log("launcher-still-running", wrapper=wrapper)

    def finish_text(self) -> str:
        if getattr(self, "guard", None):
            full = self.guard.read_text(self.boot_log, require_live=self.alive())
        else:
            full = self.boot_log.read_text(errors="replace") if self.boot_log else ""
        offset = getattr(self, "_gen_offset", 0)
        return full[offset:]

    def store_witness(self, leg: str) -> bool | None:
        token = getattr(self.args, "store_witness", None)
        if not token:
            return None
        if self.is_same_pid_restart() and leg == "restart":
            if getattr(self, "guard", None):
                full_text = self.guard.read_text(self.boot_log, require_live=self.alive())
            else:
                full_text = self.boot_log.read_text(errors="replace") if self.boot_log else ""
            offset = getattr(self, "_gen_offset", 0)
            if token == "[NVRAM-NATIVE-WIRE] OWNER admitted":
                present = (token in full_text[:offset]) and (
                    NVRAM_RESTART_RETAINED in full_text[offset:]
                )
            else:
                present = token in full_text[offset:]
        else:
            present = token in self.finish_text()
        self.result.setdefault("store_witness", {})[leg] = {
            "token": token,
            "present": present,
            "boot_log": str(self.boot_log),
        }
        return present

    def special_y(self, labels: tuple[str, ...], timeout: float = 30.0) -> int:
        deadline = time.monotonic() + timeout
        last: Exception | None = None
        refusal = None
        while time.monotonic() < deadline and self.alive():
            try:
                snap = self.snapshot(timeout=min(5.0, max(0.0, deadline - time.monotonic())))
            except (TimeoutError, uidump.SnapshotUnavailable) as exc:
                last = exc
                if isinstance(exc, uidump.SnapshotUnavailable):
                    refusal = exc
                time.sleep(min(0.5, max(0.0, deadline - time.monotonic())))
                continue
            if time.monotonic() >= deadline:
                break
            special = snap.menu_bar.menu("Special") if snap.menu_bar else None
            if (
                _HOOKS["finder_authenticated"](snap)  # type: ignore[operator]
                and special is not None
                and special.items
            ):
                return special_item_y(snap, labels)
            last = GuestFailure("Finder Special menu not yet published")
            time.sleep(min(0.5, max(0.0, deadline - time.monotonic())))
        detail = f"; last snapshot refusal: {refusal}" if refusal and refusal is not last else ""
        raise GuestFailure(f"Special {labels} unavailable: {last}{detail}") from last

    def _special_select_kwargs(self, item_label: str) -> dict:
        del item_label
        return {}

    def shutdown(self, ordinal: str) -> None:
        log_path = self.boot_log

        def started() -> bool:
            return not self.alive() or session._has_powerdown_ack(
                log_path.read_text(errors="replace")
            )

        try:
            y = self.special_y(("Shut Down", "Shut Down "))
            _finder_shutdown_select(
                self.vnc,
                item_y=y,
                confirm=started,
                timeout=45.0,
                **self._special_select_kwargs("Shut Down"),
            )
            how = "finder-menu"
        except (vnc_driver.HeldMenuCleanupError, shared_driver.SharedDriverError):
            raise
        except Exception as exc:
            self.log("shutdown-menu-fallback", error=repr(exc))
            pid: int | None = None
            how = "power-key-sigusr1"
            if getattr(self, "guard", None) is not None:
                try:
                    self.guard.verify()
                    pid = self.guard.identity.emulator_pid
                except session.LifecycleLeaseExited:
                    if self.alive():
                        raise HarnessRefusal(
                            f"{ordinal}: guard reported exited while launcher still alive"
                        )
                    self.log("shutdown-menu-fallback-already-exited", ordinal=ordinal)
                    how = "already-exited"
                except session.LifecycleLeaseError:
                    pid = None
            else:
                pid = _HOOKS["lease_emulator_pid"](log_path)  # type: ignore[operator]
            if how != "already-exited":
                if pid is None:
                    raise HarnessRefusal(f"{ordinal}: no lease-matched emulator PID for Shut Down")
                os.kill(pid, signal.SIGUSR1)
        waited = shutdown_wait.wait_for_shutdown(
            poll=shutdown_wait.popen_poll(self.proc),
            read_log=shutdown_wait.LogTail(log_path).read,
            policy=shutdown_wait.WaitPolicy.for_base(self.args.shutdown_timeout),
        )
        code = self.proc.wait(timeout=60)
        self.reader.thread.join(timeout=5.0)
        powerdown = session._has_powerdown_ack(log_path.read_text(errors="replace"))
        self.log("shutdown", ordinal=ordinal, how=how, exit=code, powerdown=powerdown)
        self.result.setdefault("shutdowns", []).append(
            {
                "ordinal": ordinal,
                "how": how,
                "exit": code,
                "powerdown": powerdown,
                "wait": waited.to_dict(),
            }
        )
        if code != 0 or not powerdown:
            raise GuestFailure(f"{ordinal}: shutdown exit={code} powerdown={powerdown}")

    def restart(self) -> None:
        log_path = self.boot_log
        gen0_offset = getattr(self, "_gen_offset", 0)

        def began() -> bool:
            if not self.alive():
                return True
            txt = log_path.read_text(errors="replace")
            return session._has_reset_ack(txt[gen0_offset:])

        _finder_shutdown_select(
            self.vnc,
            item_y=self.special_y(("Restart",)),
            confirm=began,
            timeout=60.0,
            **self._special_select_kwargs("Restart"),
        )
        self.log("restart-requested", boot_log=log_path)
        deadline = time.monotonic() + 30.0
        full_text = ""
        unwind: tuple[int, str] | None = None
        while time.monotonic() < deadline and self.alive():
            if self.guard:
                self.guard.verify()
            full_text = (
                self.guard.read_text(log_path, require_live=self.alive())
                if self.guard
                else log_path.read_text(errors="replace")
            )
            unwind = session._find_reset_unwind(full_text, gen0_offset)
            if session._has_reset_ack(full_text[gen0_offset:]) and unwind is not None:
                break
            time.sleep(0.2)
        if unwind is None:
            unwind = session._find_reset_unwind(full_text, gen0_offset)
        if unwind is None:
            raise GuestFailure(
                f"same-PID restart did not observe {CUDA_UNWIND} or {session.PMU_UNWIND_MARKER}"
            )
        unwind_idx, unwind_marker = unwind
        gen1_offset = unwind_idx + len(unwind_marker)
        if gen1_offset < len(full_text) and full_text[gen1_offset] == "\n":
            gen1_offset += 1
        self._gen_offset = gen1_offset
        self.await_ready("restart", launch_timeout=self.args.launch_timeout)
        full_text = (
            self.guard.read_text(log_path, require_live=self.alive())
            if self.guard
            else log_path.read_text(errors="replace")
        )
        proof = same_pid_restart_proof(
            full_text, gen0_offset, gen1_offset, log_path, self.boot_log, self.alive(),
        )
        self.result["restart_proof"] = proof
        self.log("same-pid-restarted", **proof)
        if not all(proof.values()):
            raise GuestFailure(f"same-PID restart verification failed: {proof}")

    def open_appearance(self) -> tuple[uidump.Snapshot, HighlightPopup]:
        volume = _HOOKS["boot_volume_name"](self.clone)  # type: ignore[operator]
        for name, parent in (
            (volume, "Desktop"),
            ("System Folder", volume),
            ("Control Panels", "System Folder"),
            (APPEARANCE, "Control Panels"),
        ):
            self.open_step(name, parent)
        return self.show_highlight_popup()

    def open_step(self, name: str, parent: str, timeout: float = 120.0) -> None:
        deadline = time.monotonic() + timeout
        state = "no snapshot"
        refusal = None
        while time.monotonic() < deadline and self.alive():
            try:
                snap = self.snapshot(timeout=min(5.0, max(0.0, deadline - time.monotonic())))
            except (TimeoutError, uidump.SnapshotUnavailable) as exc:
                if isinstance(exc, uidump.SnapshotUnavailable):
                    refusal = exc
                else:
                    state = repr(exc)
                time.sleep(min(0.5, max(0.0, deadline - time.monotonic())))
                continue
            if time.monotonic() >= deadline:
                break
            front = snap.front_window()
            if front is not None and front.title == name and front.visible and not front.suspect:
                self.log("opened", name=name)
                return
            parent_front = (
                front is not None
                and not snap.modal_active
                and not front.is_dialog
                and _HOOKS["finder_authenticated"](snap)  # type: ignore[operator]
                and (front.title == parent or (parent == "Desktop" and front.role == "desktop"))
            )
            if not parent_front:
                state = f"front={front.title if front else None!r}; waiting for {parent!r}"
                time.sleep(min(0.5, max(0.0, deadline - time.monotonic())))
                continue
            try:
                uidump.finder_open_and_wait(
                    self.vnc,
                    self.ui,
                    name,
                    window_title=name,
                    parent_title=parent,
                    attempts=1,
                    timeout=15.0,
                    decision_deadline=deadline,
                    alive=self.alive,
                )
            except (TimeoutError, uidump.SnapshotUnavailable) as exc:
                if isinstance(exc, uidump.SnapshotUnavailable):
                    refusal = exc
                else:
                    state = f"open not yet visible: {exc}"
                time.sleep(min(0.5, max(0.0, deadline - time.monotonic())))
        if refusal is not None:
            state += f"; last snapshot refusal: {refusal}"
        raise GuestFailure(f"could not open {name!r} from {parent!r}: {state}")

    def show_highlight_popup(self, attempts: int = 4) -> tuple[uidump.Snapshot, HighlightPopup]:
        last = "no snapshot"
        for attempt in range(attempts):
            deadline = time.monotonic() + 6.0
            snap = popup = None
            while time.monotonic() < deadline and self.alive():
                snap = self.snapshot()
                popup = find_highlight_popup(snap)
                if popup is not None and popup.visible:
                    return snap, popup
                time.sleep(0.5)
            if snap is None:
                break
            self.capture(f"appearance-tab-{attempt}", snap)
            front = snap.front_window()
            if front is None or APPEARANCE not in front.title:
                last = f"front window is {front.title if front else None!r}, not Appearance"
                continue
            tab = _tab_control(front)
            if tab is None or popup is None:
                last = "Appearance layout differs from the measured 9.2.2 panel"
                break
            x, y = tab.left + APPEARANCE_TAB_REL[0], tab.top + APPEARANCE_TAB_REL[1]
            self.log("appearance-tab-click", x=x, y=y, attempt=attempt)
            self.vnc.held_click(x, y, settle=2.0, hold=0.35)
            last = "clicked the Appearance tab; Highlight popup still hidden"
        raise GuestFailure(f"Highlight Color popup never became visible: {last}")

    def drag_popup(self, popup: HighlightPopup, dy: int, tag: str) -> None:
        cx, cy = popup.item.rect.center
        y = min(max(cy + dy, MENU_TOP_Y), self.screen_height - 4)
        path = self.artifacts / f"popup-open-{tag}.png"
        self.vnc.held_menu_review_select(
            cx, cy, str(path), lambda _path: (cx - 20, y - 2, cx + 20, y + 3), settle=1.5,
        )

    def select_color(self, spec: str, attempts: int = 6) -> dict:
        if is_black_spec(spec):
            return self.select_black(spec)
        entry: dict = {"spec": spec, "converged": False, "attempts": []}
        snap, popup = self.show_highlight_popup()
        target = resolve_color(popup, spec)
        entry.update(
            index=target,
            name=popup.label(target),
            source=popup.source,
            before_index=popup.selected,
            count=popup.count,
        )
        before_rgb = rgb_hex(snap.hilite_rgb)
        already = popup.selected == target
        offset = 0.0
        row_height = self.args.row_height
        for attempt in range(attempts):
            if popup.selected == target:
                break
            start = popup.selected
            dy = plan_popup_drag(start, target, row_height=row_height, offset=offset)
            self.drag_popup(popup, dy, f"{target}-{attempt}")
            landed = None
            last_seen = None
            deadline = time.monotonic() + 8.0
            while time.monotonic() < deadline and self.alive():
                time.sleep(0.43)  # Non-harmonic with 9.2.2 Control Strip Extension's 0.50 s poll.
                snap = self.snapshot()
                cur = find_highlight_popup(snap)
                if cur is not None:
                    last_seen = cur
                    if cur.selected != start:
                        landed = cur
                        break
                else:
                    front = snap.front_window()
                    if front is not None and front.title == PICKER_TITLE:
                        last_seen = None
                        break
            if landed is None:
                landed = last_seen
            record = {
                "from": start,
                "dy": dy,
                "row_height": row_height,
                "offset": offset,
                "landed": landed.selected if landed else None,
            }
            entry["attempts"].append(record)
            self.log("popup-drag", color=spec, **record)
            if landed is None:
                front = snap.front_window()
                if front is not None and front.title == "Color Picker":
                    self.log("color-picker-cancelled", color=spec)
                    self.vnc.key("esc")
                    snap, landed = self.show_highlight_popup()
                    popup = landed
                    continue
                raise GuestFailure("Highlight popup disappeared after a drag")
            if landed.selected != start and landed.selected != target:
                offset = learn_offset(dy, start, landed.selected, row_height)
            elif landed.selected == start and offset != 0.0:
                # An offset learned from a slow drag can overshoot past item 1 and cancel the popup;
                # reset offset so the next attempt tries the unshifted row delta.
                offset = 0.0
            popup = landed
        rgb = None
        deadline = time.monotonic() + 12.0
        while time.monotonic() < deadline and self.alive():
            snap = self.snapshot()
            popup = find_highlight_popup(snap) or popup
            rgb = rgb_hex(snap.hilite_rgb)
            if popup.selected == target and rgb is not None and (rgb != before_rgb or already):
                time.sleep(0.5)
                again = self.snapshot()
                if rgb_hex(again.hilite_rgb) == rgb:
                    snap = again
                    entry.update(converged=True, hiliteRGB=rgb, before=before_rgb)
                    break
            time.sleep(0.5)
        if not entry["converged"]:
            entry.update(
                reason=f"selected={popup.selected} target={target} rgb={rgb} before={before_rgb}",
                hiliteRGB=rgb,
            )
        self.result["readings"].append(reading(snap, f"color:{spec}", index=target))
        self.capture(f"color-{target}", snap)
        self.log(
            "color",
            spec=spec,
            index=target,
            converged=entry["converged"],
            hiliteRGB=entry.get("hiliteRGB"),
        )
        self.result["colors"].append(entry)
        return entry

    def select_black(self, spec: str, attempts: int = 4) -> dict:
        entry: dict = {"spec": spec, "converged": False, "attempts": [], "name": "Black"}
        snap, popup = self.show_highlight_popup()
        target = popup.count
        if popup.label(target) != OTHER_LABEL:
            raise GuestFailure(
                f"Highlight popup's last item is {popup.label(target)!r}, not "
                f"{OTHER_LABEL!r}; refusing to drive an unmeasured layout"
            )
        before_rgb = rgb_hex(snap.hilite_rgb)
        entry.update(
            index=target,
            source=popup.source,
            before_index=popup.selected,
            count=popup.count,
            before=before_rgb,
        )
        rgb = None
        for attempt in range(attempts):
            record: dict = {"attempt": attempt}
            entry["attempts"].append(record)
            picker = self.open_color_picker(popup, record)
            if picker is None:
                record["outcome"] = "picker-not-opened"
                self.log("black-attempt", **record)
                snap, popup = self.show_highlight_popup()
                continue
            pane = self.zero_picker(picker, record)
            if pane is None:
                record["outcome"] = "no-known-pane"
                self.cancel_picker(record)
                snap, popup = self.show_highlight_popup()
                continue
            if record.get("new_swatch_black") is False:
                record["outcome"] = "swatch-not-black"
                self.cancel_picker(record)
                snap, popup = self.show_highlight_popup()
                continue
            if not self.picker_ok(pane, record):
                record["outcome"] = "ok-not-taken"
                self.cancel_picker(record)
                snap, popup = self.show_highlight_popup()
                continue
            deadline = time.monotonic() + 12.0
            while time.monotonic() < deadline and self.alive():
                snap = self.snapshot()
                popup = find_highlight_popup(snap) or popup
                rgb = rgb_hex(snap.hilite_rgb)
                if popup.selected == target and rgb == BLACK_RGB:
                    time.sleep(0.5)
                    again = self.snapshot()
                    if rgb_hex(again.hilite_rgb) == rgb:
                        snap = again
                        entry.update(
                            converged=True, hiliteRGB=rgb, changed=before_rgb != BLACK_RGB,
                        )
                        break
                time.sleep(0.5)
            record.update(
                outcome="converged" if entry["converged"] else "rgb-not-black",
                rgb=rgb,
                selected=popup.selected,
            )
            self.log("black-attempt", **record)
            if entry["converged"]:
                break
            snap, popup = self.show_highlight_popup()
        if not entry["converged"]:
            entry.update(
                reason=f"black not reached in {attempts} attempts: rgb={rgb} selected={popup.selected} before={before_rgb}",
                hiliteRGB=rgb,
            )
        self.result["readings"].append(reading(snap, f"color:{spec}", index=target))
        self.capture("color-black", snap)
        self.log(
            "color",
            spec=spec,
            index=target,
            converged=entry["converged"],
            hiliteRGB=entry.get("hiliteRGB"),
            changed=entry.get("changed"),
        )
        self.result["colors"].append(entry)
        return entry

    def open_color_picker(
        self, popup: HighlightPopup, record: dict, tries: int = 4,
    ) -> uidump.Snapshot | None:
        target = popup.count
        offset = 0.0
        row_height = self.args.row_height
        drags = record.setdefault("drags", [])
        for n in range(tries):
            start = popup.selected
            dy = plan_popup_drag(start, target, row_height=row_height, offset=offset)
            self.drag_popup(popup, dy, f"other-{record['attempt']}-{n}")
            landed = None
            deadline = time.monotonic() + 8.0
            while time.monotonic() < deadline and self.alive():
                time.sleep(0.5)
                snap = self.snapshot()
                front = snap.front_window()
                if front is not None and front.title == PICKER_TITLE:
                    drags.append({"from": start, "dy": dy, "landed": "picker"})
                    self.capture(f"picker-{record['attempt']}", snap)
                    return snap
                landed = find_highlight_popup(snap)
                if landed is not None and landed.selected != start:
                    break
            drags.append({"from": start, "dy": dy, "landed": landed.selected if landed else None})
            if landed is None:
                return None
            if landed.selected not in (start, target):
                offset = learn_offset(dy, start, landed.selected, row_height)
            popup = landed
        return None

    def zero_picker(self, snap: uidump.Snapshot, record: dict) -> str | None:
        found = picker_pane(snap.front_window())
        tried: list[tuple[int, int]] = []
        while found is None:
            front = snap.front_window()
            if front is None or front.title != PICKER_TITLE:
                return None
            rows = [row for row in reversed(picker_list_rows(front)) if row not in tried]
            if not rows:
                record["pane"] = None
                return None
            x, y = rows[0]
            tried.append((x, y))
            self.vnc.held_click(x, y, settle=1.0, hold=0.25)
            time.sleep(1.0)
            snap = self.snapshot()
            found = picker_pane(snap.front_window())
        name, fields = found
        record.update(pane=name, list_clicks=tried, typed=[])
        for field in fields:
            record["typed"].append(self.type_zero(field))
        time.sleep(1.0)
        snap = self.snapshot()
        record["new_swatch_black"] = self.swatch_black(snap, f"swatch-{record['attempt']}")
        return name

    def field_text(self, field: uidump.Item) -> str | None:
        front = self.snapshot().front_window()
        live = next(
            (
                it.live
                for it in (front.items if front else [])
                if it.index == field.index and it.live is not None
            ),
            None,
        )
        if live is None or live.focused is not True or live.text is None:
            return None
        return live.text

    def type_zero(self, field: uidump.Item, tries: int = 3) -> bool:
        x, y = field.rect.right - 3, field.rect.center[1]
        confirmed = False
        for _ in range(tries):
            self.vnc.held_click(x, y, settle=1.0, hold=0.25)
            time.sleep(0.5)
            text = self.field_text(field)
            for _ in range((len(text) if text is not None else 4) + 1):
                self.vnc.key("bsp")
                time.sleep(0.15)
            self.vnc.type_text("0", delay=0.15)
            time.sleep(0.5)
            if (self.field_text(field) or "").strip() == "0":
                confirmed = True
                break
        self.vnc.key("tab")
        time.sleep(0.5)
        return confirmed

    def swatch_black(self, snap: uidump.Snapshot, tag: str) -> bool | None:
        front = snap.front_window()
        rect = picker_new_swatch(front) if front is not None else None
        if rect is None or self.vnc is None:
            return None
        path = self.artifacts / f"{tag}.png"
        try:
            from PIL import Image

            self.vnc.capture(str(path))
            with Image.open(path) as image:
                rgb = image.convert("RGB")
                pixels = [
                    rgb.getpixel(self.vnc.canvas_point(x, y))
                    for x in range(rect.left + 6, rect.right - 5, 6)
                    for y in range(rect.top + 6, rect.bottom - 5, 6)
                ]
        except Exception as exc:
            self.log("swatch-unread", error=repr(exc))
            return None
        return swatch_is_black(pixels)

    def picker_ok(self, pane: str, record: dict) -> bool:
        absent = 0
        for attempt in range(2):
            snap = self.snapshot()
            clicked = False
            deadline = time.monotonic() + 8.0
            while time.monotonic() < deadline and self.alive():
                front = snap.front_window()
                picker_present = any(w.title == PICKER_TITLE for w in snap.windows)
                appearance = (
                    front is not None
                    and front.title == APPEARANCE
                    and find_highlight_popup(snap) is not None
                )
                absent = absent + 1 if not picker_present and appearance else 0
                if absent >= 2:
                    record.update(ok=pane, ok_absence_samples=absent)
                    return True
                if not clicked and front is not None and front.title == PICKER_TITLE:
                    try:
                        ok = uidump.find_item(front, text="OK", type="button", actionable=True)
                    except AssertionError:
                        return False
                    self.vnc.held_click(*ok.rect.center, settle=1.0, hold=0.25)
                    record.setdefault("ok_clicks", []).append(attempt)
                    clicked = True
                time.sleep(0.5)
                snap = self.snapshot()
        return False

    def cancel_picker(self, record: dict) -> None:
        front = self.snapshot().front_window()
        if front is not None and front.title == PICKER_TITLE:
            self.vnc.key("esc")
            record["cancelled"] = True
            time.sleep(1.0)
        self.log("black-attempt", **record)

    def close_appearance(self, attempts: int = 3) -> None:
        for attempt in range(attempts):
            self.vnc.key("super-q")
            deadline = time.monotonic() + 15.0
            while time.monotonic() < deadline and self.alive():
                snap = self.snapshot()
                if (
                    _HOOKS["finder_authenticated"](snap)  # type: ignore[operator]
                    and not snap.find(title_contains=APPEARANCE)
                ):
                    self.log("appearance-closed", attempt=attempt)
                    return
                time.sleep(0.5)
        raise GuestFailure("Appearance did not quit back to Finder")


def drive(run: Run) -> None:
    args = run.args
    run.launch("boot")
    initial = run.read("initial")
    run.result["initial"] = initial["hiliteRGB"]
    run.result["initial_is_factory_lavender"] = initial["hiliteRGB"] == FACTORY_LAVENDER
    run.open_appearance()
    order = [c for c in args.colors if c != args.persist_color] + [args.persist_color]
    chosen = None
    for spec in order:
        entry = run.select_color(spec)
        if spec == args.persist_color and entry["converged"]:
            chosen = entry["hiliteRGB"]
    run.result["chosen"] = chosen
    run.close_appearance()
    run.read("before-restart")
    run.restart()
    after_restart = run.read("after-restart")
    run.result["restart"] = dict(
        zip(
            ("verdict", "reason"),
            leg_verdict(
                chosen,
                run.result["initial"],
                after_restart["hiliteRGB"],
                store_witness=run.store_witness("restart"),
            ),
        )
    )
    run.shutdown("restart")
    run.launch("relaunch")
    after_relaunch = run.read("after-relaunch")
    run.result["relaunch"] = dict(
        zip(
            ("verdict", "reason"),
            leg_verdict(
                chosen,
                run.result["initial"],
                after_relaunch["hiliteRGB"],
                store_witness=run.store_witness("relaunch"),
            ),
        )
    )
    run.shutdown("relaunch")


def main(
    argv: list[str] | None = None,
    *,
    observer=None,
    driver=None,
    result_judge=None,
    run_factory=None,
) -> int:
    argv = list(sys.argv[1:] if argv is None else argv)
    trailing: list[str] = []
    if "--" in argv:
        split = argv.index("--")
        argv, trailing = argv[:split], argv[split + 1:]
    ap = argparse.ArgumentParser(description="Highlight-colour persistence acceptance")
    ap.add_argument("--system", type=Path, required=True, help="installed 9.2.2 disk (cloned)")
    ap.add_argument("--artifacts", type=Path, help="evidence directory (default: new tmp dir)")
    ap.add_argument(
        "--keep-work",
        type=Path,
        metavar="DIR",
        help="retain the clone (DIR/target.dsk) and HOME (DIR/home); must not exist",
    )
    ap.add_argument("--work-dir", type=Path, help="parent for the scratch clone/HOME")
    ap.add_argument(
        "--env",
        action="append",
        default=[],
        metavar="K=V",
        help="extra emulator env for every launch (repeatable)",
    )
    ap.add_argument(
        "--colors",
        nargs="+",
        default=list(DEFAULT_COLORS),
        help=f"Highlight Color names to select in session (default {DEFAULT_COLORS})",
    )
    ap.add_argument(
        "--persist-color",
        default=DEFAULT_PERSIST,
        help="the colour left selected for the Restart/relaunch legs",
    )
    ap.add_argument(
        "--store-witness",
        metavar="TOKEN",
        help="literal boot-log text proving the persistent store was loaded on a launch",
    )
    native_nvram.add_argument(ap)
    ap.add_argument(
        "--negative-control",
        action="store_true",
        help="expect both legs REVERTED (wire-OFF control) instead of PERSISTED",
    )
    ap.add_argument(
        "--no-admit",
        dest="admit",
        action="store_false",
        help="do not wrap each launch in ns-boot-lock.sh shared",
    )
    ap.add_argument("--boot-timeout", type=int, default=360, help="per-launch slot timeout (s)")
    ap.add_argument("--launch-timeout", type=float, default=900.0)
    ap.add_argument("--ready-timeout", type=float, default=240.0)
    ap.add_argument("--settle", type=float, default=8.0)
    ap.add_argument("--assistant-wait", type=float, default=20.0)
    ap.add_argument("--shutdown-timeout", type=float, default=90.0)
    ap.add_argument(
        "--row-height",
        type=float,
        default=ROW_HEIGHT,
        help="first-guess popup row pitch in guest px (re-planned from readback)",
    )
    ap.add_argument("--min-free-gib", type=float, default=MIN_FREE_GIB)
    args = ap.parse_args(argv)
    args.emulator_args = trailing
    args.colors = ["Black" if is_black_spec(c) else c for c in args.colors]
    if is_black_spec(args.persist_color):
        args.persist_color = "Black"
    try:
        args.env = parse_env(args.env)
        nvram_pass_fds(trailing)
    except argparse.ArgumentTypeError as exc:
        ap.error(str(exc))
    if args.persist_color not in args.colors:
        args.colors.append(args.persist_color)
    if not args.system.is_file():
        ap.error(f"--system {args.system} is not a file")
    keep = args.keep_work.resolve() if args.keep_work else None
    if keep is not None and (keep.exists() or keep.is_symlink()):
        ap.error(f"--keep-work {keep} already exists")

    artifacts = (args.artifacts or Path(tempfile.mkdtemp(prefix="hilite-persistence-"))).resolve()
    artifacts.mkdir(parents=True, exist_ok=True)

    def _unmeasured(reason: str, *, native_record: dict | None = None) -> int:
        payload: dict = {
            "system": str(args.system),
            "negative_control": args.negative_control,
            "persist_color": args.persist_color,
            "verdict": "UNMEASURED",
            "reasons": [reason],
        }
        if native_record is not None:
            payload["native_nvram"] = native_record
        (artifacts / "hilite-persistence.json").write_text(
            json.dumps(payload, indent=2, default=str) + "\n"
        )
        print(f"HILITE-PERSISTENCE: UNMEASURED {reason} evidence={artifacts}", flush=True)
        return 3

    # Caller-owned handoffs (e.g. run_nvram.py positive stages) pass --nvram-*
    # directly; embedded callers (nvram_app/nvram_reset_lane via run_factory, or
    # run_nvram.py legacy stages with observer + NS_NVRAM_NATIVE_WIRE=0) own
    # NVRAM wire setup themselves and must not wrap or fail on missing handoffs.
    caller_nvram = native_nvram.caller_owned(trailing)
    embedded_caller = run_factory is not None or (
        observer is not None
        and any(item == "NS_NVRAM_NATIVE_WIRE=0" for item in args.env)
    )
    native: native_nvram.LaunchInputs | None = None
    if not caller_nvram and not embedded_caller:
        if args.native_nvram == "off" and not args.negative_control:
            return _unmeasured(
                "--native-nvram off requires --negative-control (wire-off cannot persist highlight colour)",
                native_record={"mode": "off"},
            )
        try:
            if args.native_nvram == "on" and not native_nvram.wrapped():
                if any(
                    item.startswith("NS_NVRAM_NATIVE_WIRE=")
                    and item != "NS_NVRAM_NATIVE_WIRE=1"
                    for item in args.env
                ):
                    return _unmeasured(
                        "--env NS_NVRAM_NATIVE_WIRE conflicts with --native-nvram on "
                        "(pass --native-nvram off --negative-control)",
                        native_record={"mode": "on"},
                    )
                rerun = [*argv, "--artifacts", str(artifacts)]
                if trailing:
                    rerun += ["--", *trailing]
                runner_script = Path(__file__).resolve().parent.parent / "run_hilite_persistence.py"
                code = native_nvram.wrap(rerun, runner_script, artifacts / "native-nvram")
                if native_nvram.refused(code):
                    return _unmeasured("native NVRAM creator refused", native_record={"mode": "on"})
                return code
            native = native_nvram.launch_inputs(args.native_nvram)
            combined_env = list(args.env)
            for item in native.env:
                if item not in combined_env:
                    combined_env.append(item)
            args.env = parse_env(combined_env)
            trailing = [*trailing, *native.trailing]
            nvram_pass_fds(trailing)
            args.emulator_args = trailing
        except (native_nvram.Unavailable, argparse.ArgumentTypeError) as exc:
            return _unmeasured(str(exc), native_record={"mode": args.native_nvram})

    wire_on = caller_nvram or (native is not None and native.mode == "on")
    if wire_on and not args.negative_control and args.store_witness is None:
        args.store_witness = DEFAULT_STORE_WITNESS

    work = Path(tempfile.mkdtemp(prefix="hilite-work-", dir=args.work_dir))
    clone, home = work / "target.dsk", work / "home"
    home.mkdir()
    _HOOKS["clone_disk"](args.system.resolve(), clone)  # type: ignore[operator]
    profile = _HOOKS["selected_profile"](clone)  # type: ignore[operator]
    if profile is None:
        shutil.rmtree(work, ignore_errors=True)
        ap.error(
            "`sheep boot --system` profile discovery refused or failed; see PROFILE-DISCOVERY diagnostic"
        )
    run = (run_factory or Run)(args, artifacts, clone, home, profile, observer=observer)
    try:
        (driver or drive)(run)
    except (
        HarnessRefusal,
        GuestFailure,
        TimeoutError,
        AssertionError,
        ValueError,
        RuntimeError,
        OSError,
    ) as exc:
        run.result["harness_errors"].append(f"{type(exc).__name__}: {exc}")
        run.log("stopped", error=repr(exc))
    finally:
        if run.vnc is not None:
            run.vnc.close(shutdown_reactor=False)
        vnc_driver.shutdown()
        if run.proc is not None and run.proc.poll() is None:
            run.stop_own_launch()
        if run.reader is not None:
            run.reader.thread.join(timeout=5.0)
            (artifacts / "launcher.out").write_text(run.reader.text())
        for launch in run.result["launches"]:
            launch_receipts = []
            for index, log in enumerate(launch.get("boot_logs", [])):
                src = Path(log)
                if src.exists():
                    shutil.copy2(src, artifacts / f"boot-{launch['ordinal']}-{index}.log")
                    launch_receipts.append(
                        _HOOKS["fast_path_receipts"](  # type: ignore[operator]
                            src.read_text(errors="replace"),
                            runner=f"hilite-persistence ({launch['ordinal']})",
                        )
                    )
            if launch_receipts:
                launch["bootLogReceipts"] = (
                    launch_receipts[-1] if len(launch_receipts) == 1 else launch_receipts
                )
        kept = _HOOKS["retain_work"](work, clone, home, keep) if keep else None  # type: ignore[operator]
        if keep is None:
            shutil.rmtree(work, ignore_errors=True)
        run.result["kept"] = kept
    verdict, reasons = (result_judge or judge)(run.result, negative_control=args.negative_control)
    if native is not None:
        native_record = native.record()
        launch_witnesses = []
        seen_logs: set[Path] = set()
        for launch in run.result["launches"]:
            ordinal = launch.get("ordinal")
            for index, log in enumerate(launch.get("boot_logs", [])):
                src = Path(log)
                try:
                    resolved = src.resolve()
                except OSError:
                    resolved = src
                if resolved in seen_logs:
                    continue
                seen_logs.add(resolved)
                copied = artifacts / f"boot-{ordinal}-{index}.log"
                target = copied if copied.exists() else src
                if target.exists():
                    w = native_nvram.witness(target.read_text(errors="replace"), native.mode)
                    launch_witnesses.append({"ordinal": ordinal, **w})
        if launch_witnesses:
            native_record["witnesses"] = launch_witnesses
            if verdict == "PASS":
                bad = [w for w in launch_witnesses if not w["ok"]]
                if bad:
                    verdict = "UNMEASURED"
                    reasons = [*reasons, *(w["reason"] for w in bad)]
        if native.mode == "on" and verdict == "PASS":
            store = native_nvram.store_witness(native)
            native_record["store"] = store
            if not store["ok"]:
                verdict = "FAIL" if store["readable"] else "UNMEASURED"
                reasons = [*reasons, store["reason"]]
        run.result["native_nvram"] = native_record
    run.result.update(verdict=verdict, reasons=reasons)
    (artifacts / "hilite-persistence.json").write_text(
        json.dumps(run.result, indent=2, default=str) + "\n"
    )
    table = ", ".join(
        f"{c.get('name')}[{c.get('index')}]={c.get('hiliteRGB')}" for c in run.result["colors"]
    )
    print(f"HILITE-COLORS: initial={run.result.get('initial')} {table}", flush=True)
    print(
        f"HILITE-PERSISTENCE: {verdict} restart={(run.result.get('restart') or {}).get('verdict')} "
        f"relaunch={(run.result.get('relaunch') or {}).get('verdict')} "
        f"{'; '.join(reasons)} evidence={artifacts}",
        flush=True,
    )
    return {"PASS": 0, "FAIL": 1}.get(verdict, 3)
