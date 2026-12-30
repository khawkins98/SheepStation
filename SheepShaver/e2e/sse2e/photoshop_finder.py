"""Stage module extracted from run_photoshop_smoke.py (#98 5C / #156)."""

from __future__ import annotations

from contextlib import ExitStack
from dataclasses import dataclass
import json
import math
import os
from pathlib import Path
import re
import shutil
import shlex
import stat
import sys
import tempfile
import time
from typing import Any
import uuid

from PIL import Image, ImageChops, ImageStat

from generate_photoshop_filter_fixture import generate as generate_filter_fixture
from generate_photoshop_filter_fixture import fixture_path, guest_walk
from sse2e import (
    drive,
    expected_failure,
    fast_path,
    file_dialog,
    finder as finder_mod,
    guards,
    jit_native_map,
    menus,
    native_nvram,
    observe,
    ocr,
    phase_profile,
    scenario,
    session,
    uidump,
    vm_policy,
    waits,
)
from sse2e.driver import UiDriver
from sse2e.journey import (
    Workload,
    capture_state as _capture_state,
    host_contention_snapshot as _host_contention_snapshot,
    start_profile as _start_profile,
    validate_provenance as _validate_provenance,
)
from sse2e.process_census import Census, CensusUnmeasured, QuitWitness
from sse2e.session import (
    BootAdmissionError,
    LeaseBoundClient,
    LifecycleLeaseError,
    REQUIRE_HEARTBEAT_QUIET_ENV,
    SlotRunner,
    UNSET_TREATMENT_VALUE,
    _ancestor_pids,
    _shared_boot_admission,
    file_sha256,
    treatment_from_environment,
    wait_for_port,
)
from sse2e.vnc import Vnc
from sse2e.photoshop_evidence import (
    DEFAULT_DISK,
    LEGACY_DIRTY_DISK,
    PHOTOSHOP,
    PROFILE,
    VMON_DISK_LABEL_CROP,
    VMON_FINDER_OPEN_TIMEOUT,
    VMON_FINDER_UIDUMP_TIMEOUT,
    _s,
)



def _finder_front_is(runner: SlotRunner, title: str,
                     snap: uidump.Snapshot | None = None) -> bool:
    """Reconcile UIDUMP with the independent front-application stream.

    Detailed JIT profiling can delay UIDUMP long enough for an otherwise
    successful Finder open to look stale. Sending another shortcut in that
    state queues input behind the profiler and can close the correct window
    later. The periodic APP record is produced independently and names the
    same guest-owned front window, so accept either current observable while
    requiring the newest APP event to match exactly.
    """
    if snap is not None:
        front = snap.front_window()
        if front is not None and front.title == title:
            return True
    for line in reversed(runner.log_text().splitlines()):
        event = _s().observe.parse_app(line)
        if event is None:
            continue
        return event.app == "Finder" and not event.modal and event.title == title
    return False


def _non_modal_guard_pipeline() -> guards.GuardPipeline:
    """Keep DSErr / DiskRepair / SoftwareUpdate guards active while driving Photoshop modals."""
    return _s().guards.GuardPipeline(
        [_s().guards.DSErrGuard(), _s().guards.DiskRepairGuard(), _s().guards.SoftwareUpdateGuard()]
    )


def _make_driver(
    runner: Any,
    vnc: Any,
    artifacts: Path | None = None,
    *,
    guard_pipeline: guards.GuardPipeline | None = None,
) -> UiDriver:
    """Construct a Layer-3 UiDriver bound to ``runner``, ``vnc``, and ``dump_dir``."""
    dump_dir = getattr(runner, "dump_dir", None)
    transport = _s().session.FilePollSnapshotTransport(dump_dir) if dump_dir is not None else None
    return UiDriver(
        session=runner,
        vnc=vnc,
        snapshot_transport=transport,
        dump_dir=dump_dir,
        artifacts_dir=artifacts,
        guard_pipeline=guard_pipeline or _s()._non_modal_guard_pipeline(),
        clock=_s().time.monotonic,
        sleep=_s().time.sleep,
        capture_bundle_on_failure=artifacts is not None,
    )


def _wait_for_finder_front(runner: SlotRunner, title: str, timeout: float,
                           refusals: list[str] | None = None) -> bool:
    deadline = _s().time.monotonic() + timeout

    def read(*, timeout):
        runner.verify()
        remaining = deadline - _s().time.monotonic()
        if remaining <= 0:
            raise TimeoutError("Finder front deadline expired before read")
        try:
            snap = _s().uidump.snapshot(runner.dump_dir, timeout=min(timeout, remaining))
        except _s().uidump.SnapshotUnavailable as exc:
            runner.verify()
            # Outer attempts may later exhaust on silence alone. Keep the
            # first refused observation for this component's public failure.
            if refusals is not None and not refusals:
                refusals.append(str(exc))
            raise
        except TimeoutError:
            # An ordinary silent read still has an independent APP witness.
            # Re-raise an unmatched silence so the wait retains its reason.
            matched = _s()._finder_front_is(runner, title)
            runner.verify()
            if not matched:
                raise
            return True
        matched = _s()._finder_front_is(runner, title, snap)
        runner.verify()
        return matched

    return _s().waits.wait_for_snapshot(
        read, bool, step=f"finder_front:{title}",
        timeout=max(0.0, deadline - _s().time.monotonic()), poll=0.2,
        snapshot_timeout=2.0, capture_bundle_on_failure=False,
        clock=_s().time.monotonic, sleep=_s().time.sleep,
    )


def _finder_opened(events: list[observe.AppEvent], snap: uidump.Snapshot,
                   title: str) -> observe.AppEvent | None:
    """Recognize a completed Open from its post-command APP suffix and fresh dump."""
    front = snap.front_window()
    ticks = snap.raw.get("ticks")
    if (not snap.nonce or type(ticks) is not int or front is None
            or snap.raw.get("modalActive") is not False
            or snap.front_window_is_dialog_record is not False or front.is_dialog):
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
        # #3127: the idle hook can report Finder's window, then service UIDUMP
        # in the Control Strip context. Admit only the observed adjacent pair
        # and corroborate the extension window in this nonce's snapshot. This
        # corroborates the window observation and cannot authorize input.
        if (split < 2 or not target.win or int(target.win, 16) != window
                or target.title != front.title or target.modal
                or not 0 <= ticks - target.ticks < 30
                or target.ticks - events[split - 2].ticks != 1):
            return None
        extension = target
        target = events[split - 2]
    else:
        extension = None
        if (not target.win or int(target.win, 16) != window or front.title != title
                or not front.active or not front.visible or front.suspect):
            return None
    if (target.app != "Finder" or target.modal or target.title != title or not target.win
            or int(target.win, 16) == 0 or (extension and int(target.win, 16) == window)):
        return None
    # A newer modal, different window, or unrelated app invalidates the
    # observation even if it arrived while the host was reading the snapshot.
    for event in events[split:]:
        if not event.modal and (event.app, event.win, event.title) == (
                target.app, target.win, target.title):
            continue
        if extension is None or event.modal or (event.app, event.win, event.title) != (
                extension.app, extension.win, extension.title):
            return None
    return target


def _actionable_finder_window(log: str, snap: uidump.Snapshot, *,
                              observing_open: bool = False,
                              ignore_utility_apps: bool = False,
                              read: dict | None = None) -> int | None:
    if read is not None:
        read.update(end_chars=len(log), reason=None, first_conflicting_app_row=None,
                    pending_app_fragment=None)
    front = snap.front_window()
    ticks = snap.raw.get("ticks")
    if (not snap.nonce or type(ticks) is not int or snap.raw.get("modalActive") is not False
            or not _s().uidump.qualified_finder_owner(snap) or front is None or not front.active
            or not front.visible or front.suspect or front.is_dialog):
        if read is not None:
            read["reason"] = "snapshot-not-actionable"
        return None
    ptr = front._d.get("ptr")
    if not isinstance(ptr, str) or not re.fullmatch(r"0x0*[1-9a-fA-F][0-9a-fA-F]*", ptr):
        if read is not None:
            read["reason"] = "invalid-window-pointer"
        return None
    window = int(ptr, 16)
    # A qualified receipt supersedes older idle context samples. A later modal
    # or handoff still requires a new receipt, even if Finder is sampled again.
    complete, _, pending = log.rpartition("\n")
    if "[APP]" in pending:
        if read is not None:
            read.update(reason="pending-app-row", pending_app_fragment=pending[:512])
        return None
    conflict = None
    for line in reversed(complete.splitlines()):
        event = _s().observe.parse_app(line)
        if event is None:
            continue
        if event.ticks < ticks:
            break
        # For observation only, a nonmodal Control Strip sample on its own
        # window does not undo a qualified Finder window read. Its idle
        # cadence varies between runs (#3127); it still vetoes keyboard input.
        if (observing_open and event.app == "Control Strip Extension" and not event.modal
                and event.win and int(event.win, 16) not in (0, window)):
            continue
        # Only _prepare_photoshop_open enables ignore_utility_apps: on
        # macos922-ref-20261229.dsk, non-modal blank-titled Control Strip
        # Extension and Folder Actions utility churn interleaves with Finder's
        # idle ticks while Finder remains the qualified foreground owner.
        if (ignore_utility_apps and not event.modal
                and event.app in ("Control Strip Extension", "Folder Actions")
                and event.title == "" and event.win
                and int(event.win, 16) not in (0, window)):
            continue
        if (event.app != "Finder" or event.modal or event.title != front.title
                or not event.win or int(event.win, 16) != window):
            if read is None:
                return None
            # This read already vetoed input. Keep walking the same bounded
            # suffix to attribute the veto to the earliest conflict in log order.
            conflict = line
    if conflict is not None:
        read.update(reason="app-conflict", first_conflicting_app_row=conflict)
        return None
    return window


def _finder_reply_advanced(snap: uidump.Snapshot, before: uidump.Snapshot) -> bool:
    # The request nonce binds the reply; guest ticks keep the current-window
    # observation on the far side of the last pre-Open Finder receipt.
    ticks = snap.raw.get("ticks")
    return snap.nonce != before.nonce and type(ticks) is int and ticks > before.raw["ticks"]


def _app_suffix(log: str, boundary: str) -> list[observe.AppEvent]:
    suffix = log[len(boundary):]
    if boundary and not boundary.endswith("\n"):
        suffix = suffix.partition("\n")[2]
    return [event for line in suffix[:suffix.rfind("\n") + 1].splitlines()
            if (event := _s().observe.parse_app(line)) is not None]


@dataclass(frozen=True)
class _FinderOpenEvidence:
    before: _s().uidump.Snapshot
    log_at_dispatch: str
    title: str

    def saw_target(self, log: str) -> bool:
        # The dispatch byte boundary orders a possible Open even when APP
        # and the pre-command UIDUMP share a 60 Hz tick. Retrying is unsafe.
        return any(event.app == "Finder" and event.title == self.title
                   and event.ticks >= self.before.raw["ticks"]
                   for event in _s()._app_suffix(log, self.log_at_dispatch))

    def matches(self, log: str, window: int, ticks: int) -> bool:
        # The pinned medium and parent constrain the requested path. APP and
        # UIDUMP expose window identity only, so require one new candidate in
        # this command's interval and never infer a directory ID or causality.
        for front in self.before.windows:
            ptr = front._d.get("ptr")
            if front.title == self.title or (
                    isinstance(ptr, str) and re.fullmatch(r"0x[0-9a-fA-F]+", ptr)
                    and int(ptr, 16) == window):
                return False
        for event in _s()._app_suffix(self.log_at_dispatch, ""):
            if event.app == "Finder" and event.win and int(event.win, 16) == window:
                return False
        before_ticks = self.before.raw["ticks"]
        confirmed = False
        for event in _s()._app_suffix(log, self.log_at_dispatch):
            same_window = bool(event.win) and int(event.win, 16) == window
            # A later matching receipt cannot restore a pointer's continuity
            # after Finder reported a different title or a modal at that address.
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
        if front is None or front.title != self.title or not _s()._finder_reply_advanced(snap, self.before):
            return None
        window = _s()._actionable_finder_window(log, snap, observing_open=True)
        if window is not None and self.matches(log, window, snap.raw["ticks"]):
            return window
        return None


def _finder_input(runner: SlotRunner, vnc: Vnc, title: str, send, *,
                  window: int | None = None, retry: _FinderOpenEvidence | None = None,
                  timeout: float = 5.0,
                  ignore_utility_apps: bool = False) -> tuple[uidump.Snapshot, int, str | None]:
    """Send once with current Finder authority, or observe an already-open retry target."""
    deadline = _s().time.monotonic() + timeout
    with _s().uidump.lease_bound_snapshots(runner.verify), _s().uidump.foreground_snapshots():
        while (remaining := deadline - _s().time.monotonic()) > 0:
            try:
                snap = _s().uidump.snapshot(runner.dump_dir, timeout=remaining)
            except (_s().uidump.ForegroundBudgetExpired, CensusUnmeasured):
                # The nonce's reply arrived but did not supply authority.
                _s().time.sleep(0.2)
                continue
            except TimeoutError:
                # A host timeout leaves request completion unknown.
                break
            front = snap.front_window()
            if front is not None and (retry is None or _s()._finder_reply_advanced(snap, retry.before)):
                if retry is not None and front.title == retry.title:
                    current = retry.current_target(runner.log_text(), snap)
                    if current is not None and _s().time.monotonic() < deadline:
                        return snap, current, None
                elif front.title == title:
                    current = _s()._actionable_finder_window(
                        "", snap, ignore_utility_apps=ignore_utility_apps)
                    if current is not None and window in (None, current):
                        try:
                            log = _s()._dispatch_finder_input(
                                runner, vnc, snap, current, send, deadline=deadline, retry=retry,
                                ignore_utility_apps=ignore_utility_apps)
                        except _s()._FinderInputRefused:
                            # A final APP veto precedes transport. A fresh receipt
                            # can try again within the same deadline.
                            pass
                        else:
                            return snap, current, log
            _s().time.sleep(0.2)
    raise RuntimeError(f"fresh actionable Finder receipt required for {title!r}")


class _FinderInputRefused(RuntimeError):
    pass


def _dispatch_finder_input(runner: SlotRunner, vnc: Vnc, snap: uidump.Snapshot,
                           window: int, send, *, deadline: float,
                           retry: _FinderOpenEvidence | None = None, close: dict | None = None,
                           ignore_utility_apps: bool = False) -> str:
    # Use the existing outer lease action exactly once. Calling the wrapped
    # VNC method here would add another lease check after the final APP veto.
    if isinstance(vnc, LeaseBoundClient):
        if vnc.runner is not runner:
            raise LifecycleLeaseError("Finder input client is bound to a different slot runner")
        vnc = vnc.client

    def dispatch(log):
        read = None
        if close is not None:
            read = close["final_guard"] = {}
        reason = None
        if _s()._actionable_finder_window(
                log, snap, ignore_utility_apps=ignore_utility_apps, read=read) != window:
            reason = "final-window-refused"
        elif retry is not None and retry.saw_target(log):
            reason = "retry-target-observed"
        elif _s().time.monotonic() >= deadline:
            reason = "final-deadline-expired"
        if reason is not None:
            if close is not None:
                close["decision"] = reason
            raise _s()._FinderInputRefused(
                f"fresh actionable Finder receipt required for {snap.front_window().title!r}")
        if close is not None:
            close["dispatch"] = "key-call-entered"
        send(vnc)
        if close is not None:
            close["dispatch"] = "key-call-returned"
        return log

    return runner.action_with_log(dispatch)


def _prepare_photoshop_open(runner: SlotRunner, vnc: Vnc, artifacts: Path) -> None:
    """Verify selection context before starting the Cmd-O profile and timer."""
    title = _s().PHOTOSHOP.folders[-1]
    # The legacy routed VM-on profile has no foreground-v1 provider. Keep
    # its menu witness and never downgrade a failed qualified request.
    qualified = runner.extra_env.get("NS_UI_FOREGROUND_SNAPSHOT") == "1"

    if qualified:
        # Use the same lease-bound APP veto as folder navigation, tolerating
        # non-modal blank-titled Control Strip / Folder Actions idle churn
        # across the host snapshot round-trip.
        before, ptr, _ = _s()._finder_input(
            runner, vnc, title, lambda client: client.type_text(_s().PHOTOSHOP.app, delay=0.06),
            timeout=15.0, ignore_utility_apps=True)
        _s().time.sleep(_s().uidump.FINDER_SELECT_SETTLE)
        selected, _, _ = _s()._finder_input(
            runner, vnc, title, lambda client: None, window=ptr,
            timeout=15.0, ignore_utility_apps=True)
    else:
        ui = _s()._make_driver(runner, vnc, artifacts)

        def context():
            snap = ui.snapshot()
            if not finder_mod.front_window_matches(snap, title=title) or not _s()._vmon_finder_front(snap, title):
                raise RuntimeError(f"Photoshop launch requires the active Finder folder {title!r}")
            ptr = snap.front_window()._d.get("ptr")
            if not ptr or not snap.nonce or type(snap.raw.get("ticks")) is not int:
                raise RuntimeError("Photoshop launch lacks fresh Finder window identity")
            return snap, ptr

        before, ptr = context()
        ui.type_text(_s().PHOTOSHOP.app, delay=0.06)
        _s().time.sleep(_s().uidump.FINDER_SELECT_SETTLE)
        selected, current = context()
        if ptr != current:
            raise RuntimeError("Photoshop launch lost the Finder window during selection")
    if not _s()._finder_reply_advanced(selected, before):
        raise RuntimeError("Photoshop launch lacks a fresh selection context")


def _open_app_from_finder(runner: SlotRunner, vnc: Vnc, window: tuple[str, int],
                          name: str, *, delay: float) -> None:
    title, ptr = window
    _s()._finder_input(runner, vnc, title, lambda client: client.type_text(name, delay=0.06), window=ptr)
    _s().time.sleep(_s().uidump.FINDER_SELECT_SETTLE)
    _s()._finder_input(runner, vnc, title, lambda client: client.key("super-o"), window=ptr)
    _s().time.sleep(delay)


def _settle_qualified_finder_desktop(runner: SlotRunner, vnc: Vnc, artifacts: Path) -> None:
    deadline = _s().time.monotonic() + 60.0
    closed = set()
    # At the normal poll cadence this covers all 60 seconds. Cap the retained
    # records independently of cadence and report any omitted observations.
    limit = 320
    samples = []
    omitted = 0
    outcome = "interrupted"
    pending_progress = None

    def note_progress(window, entry):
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
        with _s().uidump.lease_bound_snapshots(runner.verify), _s().uidump.foreground_snapshots():
            while (remaining := deadline - _s().time.monotonic()) > 0:
                action_deadline = min(deadline, _s().time.monotonic() + 5.0)
                entry = dict(nonce=None, ticks=None, window=None, precheck=None, final_guard=None,
                             decision="snapshot-interrupted", dispatch="not-attempted")
                if len(samples) < limit:
                    samples.append(entry)
                else:
                    omitted += 1
                try:
                    snap = _s().uidump.snapshot(runner.dump_dir, timeout=min(3.0, remaining))
                except (_s().uidump.ForegroundBudgetExpired, CensusUnmeasured) as exc:
                    entry.update(decision="foreground-refused", detail=str(exc))
                    if isinstance(exc, _s().uidump.ForegroundBudgetExpired):
                        entry.update(decision="foreground-budget-expired", nonce=exc.nonce,
                                     ticks=exc.receipt.get("ticks"))
                    _s().time.sleep(0.2)
                    continue
                except TimeoutError as exc:
                    entry.update(decision="snapshot-timeout", detail=str(exc))
                    continue
                front = snap.front_window()
                entry.update(nonce=snap.nonce, ticks=snap.raw.get("ticks"),
                             window=None if front is None else dict(
                                 ptr=front._d.get("ptr"), title=front.title,
                                 window_class=front.window_class),
                             decision="precheck-read-interrupted")
                entry["precheck"] = {}
                # Close candidates get their APP check inside the lease action.
                # Reading it twice would consume two process scans on the short
                # interval between a Finder reply and a Control Strip callback.
                window = _s()._actionable_finder_window("", snap, read=entry["precheck"])
                check_log = window is not None and (front.title == "Desktop" or window in closed)
                if check_log:
                    window = _s()._actionable_finder_window(runner.log_text(), snap, read=entry["precheck"])
                    if window is not None:
                        note_progress(window, entry)
                entry["precheck"]["app_checked"] = check_log
                in_time = window is not None and _s().time.monotonic() < deadline
                if window is None:
                    entry["decision"] = "precheck-refused"
                elif not in_time:
                    entry["decision"] = "precheck-deadline-expired"
                elif front.title == "Desktop":
                    entry["decision"] = outcome = "desktop-observed"
                    return
                # The installed SimpleText medium restores these Finder windows
                # after READY (#3127). Close each observed window at most once
                # so a late handoff cannot redirect a queued shortcut.
                elif (front.title not in ("AppleWorks 6", "Applications (Mac OS 9)", "untitled")
                      or front.window_class != "document"):
                    entry["decision"] = "window-outside-close-policy"
                    if pending_progress is not None:
                        checked = _s()._actionable_finder_window(runner.log_text(), snap,
                                                           read=entry["precheck"])
                        entry["precheck"]["app_checked"] = True
                        if checked is not None:
                            note_progress(checked, entry)
                elif window in closed:
                    entry["decision"] = "close-already-sent"
                else:
                    entry["decision"] = "guarded-action-interrupted"
                    try:
                        _s()._dispatch_finder_input(
                            runner, vnc, snap, window, lambda client: client.key("super-w"),
                            deadline=action_deadline, close=entry)
                    except _s()._FinderInputRefused:
                        pass  # A handoff needs a new receipt. No Close was sent.
                    except BaseException as exc:
                        entry["error_type"] = type(exc).__name__
                        raise
                    else:
                        note_progress(window, entry)
                        closed.add(window)
                        entry.update(decision="close-dispatched", next_actionable_window=None,
                                     first_actionable_window_change=None)
                        pending_progress = (window, entry)
                        _s().time.sleep(1.0)
                        continue
                _s().time.sleep(0.2)
        outcome = "settle-timeout"
        raise RuntimeError("qualified Finder did not settle to Desktop within 60s")
    finally:
        # Persist only after the settle loop exits. These host observations
        # establish a key call and later window reads, with guest delivery
        # and causality unmeasured. Null means the observation is missing.
        try:
            (artifacts / "startup-close.json").write_text(json.dumps(dict(
                schema_version=1, outcome=outcome, samples=samples, omitted_samples=omitted,
                log_boundary_unit="decoded characters", guest_key_delivery="UNMEASURED",
            ), indent=2) + "\n")
        except OSError as exc:
            print(f"startup Close receipt UNMEASURED: {exc}", file=sys.stderr)


def _vmon_finder_front(snap: uidump.Snapshot, title: str) -> bool:
    """Require a current Finder receipt; old APP lines cannot certify VM-on UI."""
    front = snap.front_window()
    menus = {menu.title for menu in snap.menu_bar.menus} if snap.menu_bar else set()
    return (snap.raw.get("sysVersion") == "9.2.2" and not snap.modal_active
            and "Special" in menus and front is not None and front.title == title
            and front.active and front.visible and not front.suspect
            and not front.is_dialog)


def _vmon_file_open_enabled(snap: uidump.Snapshot) -> bool:
    if snap.menu_bar is None:
        return False
    return any(item.text == "Open" and item.enabled
               for menu in snap.menu_bar.menus if menu.title == "File"
               for item in menu.items)


def _vmon_indexing_progress(snap: uidump.Snapshot) -> bool:
    """Admit passive startup waiting for the observed FBC progress window."""
    front = snap.front_window()
    dialogs = [window for window in snap.windows if window.visible and window.is_dialog]
    about = any(item.text == "About Find by Content Indexing"
                for menu in snap.menu_bar.menus if menu.role == "apple"
                for item in menu.items) if snap.menu_bar else False
    return (snap.raw.get("sysVersion") == "9.2.2"
            and snap.raw.get("modalActive") is False and about
            and front is not None and dialogs == [front]
            and front.title == "Indexing Progress" and front.window_class == "dialog"
            and front.active and not front.suspect and front.wdef_variant == 0
            and any(item.type == "button" and item.text == "Cancel" for item in front.items)
            and any(item.type == "control" and item.text == "Progress bar" for item in front.items))


def _vmon_disk_label_selected(frame: Path) -> bool:
    """Recognize this pinned medium's inverse `untitled` label, not generic icons.

    W13's six rendered frames and W14's preaction frame have black label
    corners with a white glyph. Their READY/blank controls do not. Combined
    with exact OCR and Finder File/Open, this admits an already-selected disk
    without typing into a task that may take the foreground mid-keystroke.
    """
    with Image.open(frame) as captured:
        if captured.size != (640, 480):
            return False
        rgb = captured.convert("RGB")
        return (rgb.getpixel((572, 65)) == (0, 0, 0)
                and rgb.getpixel((610, 65)) == (0, 0, 0)
                and rgb.getpixel((590, 65)) == (255, 255, 255))


def _post_ready_dserr(log: str) -> str | None:
    """First post-READY $AF0 transition to a real error code, if the log has one."""
    ready = log.rfind("[READY]")
    if ready < 0:
        return None
    for match in _s()._AF0_LIVE.finditer(log, ready):
        if match.group(1) not in ("0000", "ffff"):
            return match.group(1)
    return None


def _coherent_vmon_dserr_check(log: str) -> dict[str, object]:
    """Authenticate DSErrCode [$AF0] as measured and clean across a Coherent VM-on run."""
    transitions = [match.group(1) for match in _s()._AF0_LIVE.finditer(log)]
    if not transitions:
        raise RuntimeError(
            "Coherent VM-on run recorded no [UI-AUTH] AF0-LIVE samples (DSErr unmeasured)")
    bad = next((code for code in transitions if code not in ("0000", "ffff")), None)
    if bad is not None:
        raise RuntimeError(f"Coherent VM-on DSErrCode non-zero transition: {bad}")
    if transitions[-1] != "0000":
        raise RuntimeError(
            f"Coherent VM-on final DSErrCode transition was not clean: {transitions[-1]}")
    return {"status": "clean", "transitions": transitions}


def _verify_coherent_vmon_log(log: str) -> dict[str, object]:
    """Verify Coherent Memory VM-on witnesses and fail closed on wrong-arm contamination."""
    lines = log.splitlines()
    if any("[VM-STATE] decision=declined" in line for line in lines):
        raise RuntimeError("Coherent VM-on arm unexpectedly declined guest VM")
    if any(line.startswith("[NW-VM-SHADOW] INSTALLED ") for line in lines):
        raise RuntimeError(
            "Coherent VM-on arm unexpectedly fell back to Routed [NW-VM-SHADOW] INSTALLED")
    architecture = next(
        (line for line in lines
         if line.startswith("[ARCHITECTURE] architecture=coherent ") and "vm=on" in line),
        None,
    )
    if architecture is None:
        raise RuntimeError(
            "Coherent VM-on log missing [ARCHITECTURE] architecture=coherent ... vm=on")
    vm_state = next(
        (line for line in lines if line.startswith("[VM-STATE] state=guest-controlled")),
        None,
    )
    if vm_state is None:
        raise RuntimeError("Coherent VM-on log missing [VM-STATE] state=guest-controlled")
    wp3_edp = next((line for line in lines if line.startswith("[WP3-EDP] ACTIVE ")), None)
    if wp3_edp is None:
        raise RuntimeError("Coherent VM-on log missing [WP3-EDP] ACTIVE")
    vm_shadow = next(
        (line for line in lines if line.startswith("[XLATE] VM-SHADOW DECLINED ")),
        None,
    )
    if vm_shadow is None:
        raise RuntimeError("Coherent VM-on log missing [XLATE] VM-SHADOW DECLINED")
    dserr = _s()._coherent_vmon_dserr_check(log)
    return {
        "architecture": architecture,
        "vm_state": vm_state,
        "wp3_edp": wp3_edp,
        "vm_shadow": vm_shadow,
        "dserr": dserr,
    }


def _vmon_restoration_seen(log: str) -> bool:
    """This Photoshop medium restores AppleWorks after the FBC Finder handoff."""
    ready = log.rfind("[READY]")
    if ready < 0:
        return False
    fbc_seen = False
    desktop_seen = False
    for line in log[ready:].splitlines():
        event = _s().observe.parse_app(line)
        if event is None:
            continue
        if event.app == "FBC Indexing Scheduler":
            fbc_seen = True
        elif event.app == "Finder" and event.title == "Desktop":
            desktop_seen = True
        elif (fbc_seen and desktop_seen and event.app == "Finder"
              and event.title == "AppleWorks 6"):
            # Startup tasks can run after Finder restores its saved window:
            # the #2337 history attempt observed Desktop/AppleWorks/FBC/AppleWorks.
            # Require a fresh Finder return after both witnesses, without
            # assuming FBC precedes Desktop. This only admits the subsequent
            # live UIDUMP, rendered-icon and menu checks; it is not action authority.
            return True
    return False


def _vmon_wait_actionable_desktop(runner: SlotRunner, vnc: Vnc,
                                  artifacts: Path, deadline: float) -> uidump.Snapshot:
    """Wait past this medium's saved-window restoration and visible icon draw.

    W12 saw two valid Desktop UIDUMPs while the screen still had no icons, then
    FBC and AppleWorks changed the front window. UI structure alone does not
    show Finder's icons; the OCR frame is a separate rendered-disk witness.
    """
    def pause(seconds):
        _s().time.sleep(min(seconds, max(0.0, deadline - _s().time.monotonic())))

    while _s().time.monotonic() < deadline and not _s()._vmon_restoration_seen(runner.log_text()):
        runner.verify(require_live=True)
        pause(0.5)
    if not _s()._vmon_restoration_seen(runner.log_text()):
        # This wait reads only the log, so check the log's own guest-error
        # record before calling the timeout censored.
        error = _s()._post_ready_dserr(runner.log_text())
        if error is not None:
            raise RuntimeError(f"Finder DSErrCode changed during startup: {error}")
        raise _s().ReadinessUnmeasured("Finder FBC/AppleWorks restoration not observed within 360s")

    stable: list[tuple[str, int, str]] = []
    closed = 0
    visual_attempt = 0
    indexing_observed = False

    def read(*, timeout):
        runner.verify(require_live=True)
        remaining = deadline - _s().time.monotonic()
        if remaining <= 0:
            raise TimeoutError("Finder desktop deadline expired before read")
        try:
            snap = _s().uidump.snapshot(runner.dump_dir, timeout=min(timeout, remaining))
        except (_s().uidump.SnapshotUnavailable, TimeoutError):
            runner.verify(require_live=True)
            # Each UIDUMP gap breaks the three consecutive desktop witnesses.
            stable.clear()
            raise
        runner.verify(require_live=True)
        dserr = snap.raw.get("dserrCode")
        if (isinstance(dserr, dict) and dserr.get("status") == "readable"
                and dserr.get("valueHex") not in ("0000", "ffff")):
            raise RuntimeError(f"Finder DSErrCode changed during startup: {dserr['valueHex']}")
        # Fatal observations keep precedence even on the final transport reply.
        if (any(window.visible and window.is_dialog for window in snap.windows)
                and not _s()._vmon_indexing_progress(snap)):
            (artifacts / "00-vmon-startup-dialog.json").write_text(
                json.dumps(snap.raw, indent=2) + "\n")
            raise RuntimeError("Finder dialog blocked post-READY startup")
        return snap

    def actionable(snap):
        nonlocal closed, visual_attempt, indexing_observed
        if any(window.visible and window.is_dialog for window in snap.windows):
            # The only admitted dialog is FBC indexing. Record it once and
            # wait passively; a progress window never authorizes Finder input.
            if not indexing_observed:
                (artifacts / "00-vmon-startup-indexing.json").write_text(
                    json.dumps(snap.raw, indent=2) + "\n")
                indexing_observed = True
            stable.clear()
            pause(0.5)
            return False
        front = snap.front_window()
        if (front is not None and front.title != "Desktop" and closed < 8
                and _s()._vmon_finder_front(snap, front.title)
                and front.window_class == "document"):
            # Bind the actual wire call first. Lookup and slot verification
            # can both consume the deadline or reveal a successor generation.
            press = getattr(getattr(vnc, "_client", None), "keyPress", None) or vnc.key

            def close():
                nonlocal closed
                if _s().time.monotonic() < deadline:
                    press("super-w")
                    closed += 1

            runner.action(close)
            stable.clear()
            pause(0.5)
            return False
        if not _s()._vmon_finder_front(snap, "Desktop"):
            stable.clear()
            pause(0.5)
            return False
        ticks = snap.raw.get("ticks")
        ptr = snap.raw.get("windows", [{}])[snap.front_index].get("ptr")
        nonce = snap.raw.get("nonce")
        if (not isinstance(ticks, int) or not isinstance(ptr, str)
                or not isinstance(nonce, str) or not nonce):
            stable.clear()
            return False
        if stable and (ptr != stable[-1][2]
                       or not 0 < ((ticks - stable[-1][1]) & 0xffffffff) < 0x80000000):
            stable.clear()
        if nonce in {item[0] for item in stable}:
            stable.clear()
        stable.append((nonce, ticks, ptr))
        if len(stable) < 3:
            return False
        frame = artifacts / f"00-vmon-desktop-visual-{visual_attempt}.png"
        label = artifacts / f"00-vmon-desktop-label-{visual_attempt}.png"
        visual_attempt += 1
        vnc.capture(str(frame))
        runner.verify(require_live=True)
        with Image.open(frame) as captured:
            if captured.size != (640, 480):
                raise RuntimeError(f"VM-on disk-label crop has unmeasured screen size "
                                   f"{captured.size}")
            crop = captured.convert("RGB").crop(_s().VMON_DISK_LABEL_CROP)
            crop.resize((crop.width * 6, crop.height * 6),
                        Image.Resampling.NEAREST).save(label)
        try:
            text = _s().ocr.read(label, psm=7)
        except _s().ocr.OcrUnavailable:
            raise
        except _s().ocr.OcrUnmeasured as exc:
            # One unreadable frame: keep sampling inside the unchanged 360 s readiness bound.
            text, failed = None, str(exc)
        (artifacts / f"00-vmon-desktop-visual-{visual_attempt - 1}.txt").write_text(
            text if text is not None else failed)
        if text is not None and text.strip().lower() == "untitled":
            runner.verify(require_live=True)
            return _s().time.monotonic() < deadline
        stable.clear()
        pause(1.0)
        return False

    try:
        return _s().waits.wait_for_snapshot(
            read, actionable, step="photoshop_vmon_rendered_desktop",
            timeout=max(0.0, deadline - _s().time.monotonic()),
            snapshot_timeout=3.0, poll=0, capture_bundle_on_failure=False,
            clock=_s().time.monotonic, sleep=_s().time.sleep,
        )
    except _s().waits.WaitTimeoutError as exc:
        raise _s().ReadinessUnmeasured(
            f"rendered Finder desktop did not stabilize within 360s: {exc}") from exc


def _vmon_open_boot_volume(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                           component: str, before: uidump.Snapshot) -> None:
    """Make the first Finder action only after selection and Open are observable."""
    old_front = before.raw.get("windows", [{}])[before.front_index].get("ptr")
    def read(*, timeout):
        return _s().uidump.snapshot(runner.dump_dir, timeout=timeout)

    def wait(step, predicate, budget=10.0, reader=read):
        return _s().waits.wait_for_snapshot(
            reader, predicate, step=step, timeout=budget,
            snapshot_timeout=3.0, poll=0.05,
            lease=lambda: runner.verify(require_live=True),
            capture_bundle_on_failure=False, clock=_s().time.monotonic, sleep=_s().time.sleep,
        )

    # Control Strip can briefly own the foreground. Refresh under the live
    # lease until Finder owns it again before authorizing disk selection.
    try:
        before = wait("photoshop_vmon_preselection_desktop",
                      lambda snap: _s()._vmon_finder_front(snap, "Desktop"))
    except _s().waits.WaitTimeoutError as exc:
        raise RuntimeError(f"Finder Desktop not current before disk selection: {exc}") from exc
    new_front = before.raw.get("windows", [{}])[before.front_index].get("ptr")
    if old_front != new_front:
        raise RuntimeError("Finder Desktop changed after visual readiness capture")
    preaction_frame = artifacts / "00-vmon-disk-preaction.png"
    vnc.capture(str(preaction_frame))
    old_ptrs = {window.get("ptr") for window in before.raw.get("windows", [])}
    def desktop_open(snap):
        return _s()._vmon_finder_front(snap, "Desktop") and _s()._vmon_file_open_enabled(snap)

    if _s()._vmon_file_open_enabled(before):
        if not _s()._vmon_disk_label_selected(preaction_frame):
            raise RuntimeError("Finder Open is enabled without selected untitled pixels")
        selected = before
    else:
        vnc.type_text(component.split(" (", 1)[0], delay=0.06)
        try:
            selected = wait("photoshop_vmon_disk_selection", desktop_open)
        except _s().waits.WaitTimeoutError as exc:
            raise RuntimeError(f"Finder did not enable File/Open for selected boot disk: {exc}") from exc
    (artifacts / "00-vmon-disk-selected.json").write_text(
        json.dumps(selected.raw, indent=2) + "\n")
    selected_frame = artifacts / "00-vmon-disk-selected.png"
    vnc.capture(str(selected_frame))
    if not _s()._vmon_disk_label_selected(selected_frame):
        raise RuntimeError("Finder Open enabled without selected untitled pixels")

    # Control Strip can become front between the screenshot and the shortcut.
    # Require one more current Finder/Open receipt, without repeating typing.
    selected_ptr = selected.raw.get("windows", [{}])[selected.front_index].get("ptr")

    def same_selected_desktop(snap):
        return (desktop_open(snap)
                and snap.raw.get("windows", [{}])[snap.front_index].get("ptr") == selected_ptr)

    try:
        wait("photoshop_vmon_disk_preopen", same_selected_desktop)
    except _s().waits.WaitTimeoutError as exc:
        raise RuntimeError(f"Finder selected disk lost current Desktop/Open before command: {exc}") from exc

    # This is the one command-key Open attempt for the first disk. A retry
    # could act after a late startup window change and open a different icon.
    vnc.key("super-o")
    command_sent_mono = _s().time.monotonic()
    stable: list[tuple[str, int, str]] = []
    last_reply: _s().uidump.Snapshot | None = None
    read_errors: dict[str, str] = {}

    def read_window(*, timeout):
        # The predicate sees only completed snapshots. A gap must invalidate
        # the previous window witness before the shared wait retries the read.
        try:
            return read(timeout=timeout)
        except (_s().uidump.SnapshotUnavailable, TimeoutError) as exc:
            stable.clear()
            key = "last_timeout" if isinstance(exc, TimeoutError) else "last_refusal"
            read_errors[key] = str(exc) or type(exc).__name__
            raise

    def opened_window(snap):
        nonlocal last_reply
        last_reply = snap
        if not _s()._vmon_finder_front(snap, component):
            stable.clear()
            return False
        front = snap.front_window()
        assert front is not None
        ptr = snap.raw.get("windows", [{}])[snap.front_index].get("ptr")
        ticks = snap.raw.get("ticks")
        nonce = snap.raw.get("nonce")
        if (not isinstance(ptr, str) or ptr in old_ptrs
                or not isinstance(ticks, int) or not isinstance(nonce, str)):
            stable.clear()
            return False
        if stable and (ptr != stable[-1][2]
                       or not 0 < ((ticks - stable[-1][1]) & 0xffffffff) < 0x80000000):
            stable.clear()
        if nonce in {item[0] for item in stable}:
            stable.clear()
        stable.append((nonce, ticks, ptr))
        return len(stable) >= 2

    try:
        snap = wait("photoshop_vmon_disk_opened", opened_window,
                    _s().VMON_FINDER_OPEN_TIMEOUT, read_window)
    except _s().waits.WaitTimeoutError as exc:
        timeout_error = exc
    else:
        (artifacts / "00-vmon-disk-open.json").write_text(
            json.dumps(snap.raw, indent=2) + "\n")
        vnc.capture(str(artifacts / "00-vmon-disk-open.png"))
        return
    # An enabled menu and selected pixels only prove the state before Cmd-O.
    # Retain what the guest and screen showed at the bound so a lost shortcut,
    # transient foreground task, and slow window can be distinguished later.
    # The two observations are sequential, not one atomic guest snapshot.
    evidence: dict[str, object] = {
        "status": "OPEN_NOT_AUTHENTICATED",
        **read_errors,
        "command": "super-o",
        "bound_seconds": _s().VMON_FINDER_OPEN_TIMEOUT,
        "elapsed_seconds": _s().time.monotonic() - command_sent_mono,
        "last_ui_reply": last_reply.raw if last_reply is not None else None,
        "frame": "00-vmon-disk-open-timeout.png",
        "frame_after_ui_reply": last_reply is not None,
    }
    try:
        vnc.capture(str(artifacts / "00-vmon-disk-open-timeout.png"))
        evidence["frame_status"] = "CAPTURED"
    except (LifecycleLeaseError, _s().guards.GuardTrippedError):
        raise
    except Exception as exc:
        evidence["frame_status"] = "UNMEASURED"
        evidence["frame_error"] = str(exc)
    (artifacts / "00-vmon-disk-open-timeout.json").write_text(
        json.dumps(evidence, indent=2) + "\n")
    raise RuntimeError(f"Finder boot disk did not open within 60s after selected Open: {timeout_error}") from timeout_error


def _open_private_unix(runner: SlotRunner, vnc: Vnc, artifacts: Path) -> None:
    """The private VM-off medium's rendered Desktop, not its early READY shell."""
    if "[EXTFS-NEWWORLD] install mounted" not in runner.log_text().splitlines():
        raise RuntimeError("private Unix navigation has no actual ExtFS mount witness")
    # The pinned Photoshop medium restores AppleWorks after the blank READY
    # Desktop (retained final2). Other media without that witness refuse.
    # Only the VM-independent current-UIDUMP Finder/menu predicates are shared
    # with VM-on; its FBC gate, timing and untitled selection pixels are not.
    # The observed 640x480 Unix label is a rendering witness only, not selection
    # or file identity; the exact opened-window/document guards still decide those.
    deadline = _s().time.monotonic() + 60.0
    seen: set[str] = set()
    last_ticks = None
    stable = []
    pending_close = None
    closed = 0
    ordinal = 0

    last_refusal = None
    completed = (_s().uidump.SnapshotUnavailable, _s().uidump.ForegroundBudgetExpired)

    def remaining():
        budget = deadline - _s().time.monotonic()
        if budget <= 0:
            raise RuntimeError("private Unix navigation did not authenticate within 60s")
        return budget

    def fresh(*, timeout=3.0):
        nonlocal last_ticks, ordinal, last_refusal

        def query():
            try:
                return _s().uidump.snapshot(runner.dump_dir, timeout=min(timeout, remaining()))
            except (TimeoutError, _s().uidump.SnapshotUnavailable) as exc:
                # A completed refusal or silent transport still has to cross
                # action's post-read ownership check before it can be scored.
                return exc

        snap = runner.action(query)
        if isinstance(snap, completed):
            nonce = (snap.nonce if isinstance(snap, _s().uidump.ForegroundBudgetExpired)
                     else snap.raw.get("nonce"))
            if not isinstance(nonce, str) or not nonce or nonce in seen:
                raise RuntimeError("private Unix refusal lacks a fresh completed nonce") from snap
            seen.add(nonce)
            last_refusal = snap
            stable.clear()
            raise snap
        if isinstance(snap, TimeoutError):
            # No matching done receipt: another request could overwrite the
            # pending nonce. Preserve the transport exception and its cause.
            if last_refusal is not None:
                nonce = (last_refusal.nonce if isinstance(last_refusal, _s().uidump.ForegroundBudgetExpired)
                         else last_refusal.raw["nonce"])
                snap.private_unix_refusal = f"previous completed refusal ({nonce}): {last_refusal}"
                raise snap from last_refusal
            raise snap
        ordinal += 1
        (artifacts / f"private-unix-ui-{ordinal}.json").write_text(json.dumps(snap.raw, indent=2)+"\n")
        nonce, ticks = snap.raw.get("nonce"), snap.raw.get("ticks")
        if (not isinstance(nonce, str) or not nonce or nonce in seen
                or type(ticks) is not int or (last_ticks is not None
                    and not 0 < ((ticks-last_ticks) & 0xffffffff) < 0x80000000)):
            return None
        seen.add(nonce)
        last_ticks = ticks
        error = snap.raw.get("dserrCode", {})
        if (error.get("status") != "readable" or error.get("valueHex") not in ("0000", "ffff")):
            raise RuntimeError("private Unix navigation lacks clean readable DSErrCode")
        screen = snap.raw.get("screen", {})
        if (screen.get("width"), screen.get("height")) != (640, 480):
            raise RuntimeError("private Unix navigation has unmeasured screen dimensions")
        if not _s().uidump.qualified_finder_owner(snap):
            return None
        return snap

    def send(name, snap, callback):
        if not _s().uidump.qualified_finder_owner(snap):
            raise RuntimeError("private Unix input lacks qualified frontmost Finder")
        if _s().time.monotonic() >= deadline:
            raise RuntimeError("private Unix action exceeded its 60s bound")
        with (artifacts/"private-unix-actions.jsonl").open("a") as receipt:
            receipt.write(json.dumps({"action": name, "before_nonce": snap.raw["nonce"],
                "before_ticks": snap.raw["ticks"], "monotonic": _s().time.monotonic()})+"\n")
        callback()

    class KeyboardGuard:
        def action(self, callback):
            def dispatch():
                remaining()
                return callback()
            return runner.action(dispatch)

    keyboard = vnc.guarded_keyboard(KeyboardGuard())

    def rendered_unix(stem):
        stem += f"-{ordinal}"
        frame, label = artifacts/(stem+".png"), artifacts/(stem+"-label.png")
        vnc.capture(str(frame))
        if _s().time.monotonic() >= deadline:
            return False
        with Image.open(frame) as image:
            if image.size != (640, 480):
                raise RuntimeError("private Unix frame has unmeasured dimensions")
            crop = image.convert("RGB").crop((566, 120, 625, 139))
            crop.resize((crop.width*6, crop.height*6), Image.Resampling.NEAREST).save(label)
        try:
            text = _s().ocr.read(label, psm=7, timeout=min(5.0, remaining()))
        except _s().ocr.OcrUnmeasured:
            return False
        (artifacts/(stem+"-label.txt")).write_text(text)
        return text.strip() == "Unix"

    def wait(step, read, matches):
        try:
            result = _s().waits.wait_for_snapshot(
                read, matches, step=step, timeout=remaining(), poll=.1,
                snapshot_timeout=3.0, transient_exceptions=completed,
                capture_bundle_on_failure=False, clock=_s().time.monotonic, sleep=_s().time.sleep,
            )
            runner.verify(require_live=True)
            remaining()
            return result
        except _s().waits.WaitTimeoutError as exc:
            raise RuntimeError(
                f"private Unix navigation did not authenticate within 60s: {exc}") from exc

    def restoration_read(*, timeout):
        # No input while startup restoration is still unobserved. Unlike VM-on,
        # this retained trajectory has no FBC event, so do not borrow that gate.
        tail = runner.log_text().rsplit("[READY]", 1)
        restored = len(tail) == 2 and any(
            (event := _s().observe.parse_app(line)) is not None and event.app == "Finder"
            and event.title == "AppleWorks 6" and not event.modal
            for line in tail[1].splitlines())
        return restored, fresh(timeout=timeout)

    authorized = None

    def restored_desktop(observation):
        nonlocal pending_close, closed, stable, authorized
        restored, snap = observation
        if snap is None or not restored:
            stable = []
            return False
        front = snap.front_window()
        if front is None or not _s()._vmon_finder_front(snap, front.title):
            stable = []
            return False
        ptr = snap.raw["windows"][snap.front_index].get("ptr")
        if not isinstance(ptr, str):
            stable = []
            return False
        if pending_close == ptr:
            # An enabled Close before Cmd-W is not an acknowledgment. Never
            # queue another close into the same unacknowledged window.
            stable = []
            return False
        pending_close = None
        if front.title != "Desktop":
            close_enabled = snap.menu_bar is not None and any(
                item.text == "Close Window" and item.enabled
                for menu in snap.menu_bar.menus if menu.title == "File" for item in menu.items)
            if front.window_class != "document" or not close_enabled or closed >= 8:
                raise RuntimeError("private Unix cannot safely close the current Finder window")
            send("close", snap, lambda: keyboard.key("super-w"))
            pending_close = ptr
            closed += 1
            stable = []
            return False
        stable = stable[-2:] + [ptr]
        if len(stable) < 3 or len(set(stable)) != 1:
            return False
        if not rendered_unix("private-unix-desktop"):
            stable = []
            return False
        current = fresh()
        if (current is None or not _s()._vmon_finder_front(current, "Desktop")
                or current.raw["windows"][current.front_index].get("ptr") != ptr):
            stable = []
            return False
        authorized = current
        return True

    wait("private_unix_restoration", restoration_read, restored_desktop)
    ptr = authorized.raw["windows"][authorized.front_index]["ptr"]
    send("select-Unix", authorized, lambda: keyboard.type_text("Unix", delay=.06))

    def selected_desktop(selected):
        if selected is None:
            return False
        if (not _s()._vmon_finder_front(selected, "Desktop")
                or selected.raw["windows"][selected.front_index].get("ptr") != ptr):
            raise RuntimeError("Finder left Desktop during private Unix selection")
        return _s()._vmon_file_open_enabled(selected)

    wait("private_unix_selection", fresh, selected_desktop)
    if not rendered_unix("private-unix-selected"):
        raise RuntimeError("private Unix label not rendered before Open")
    current = fresh()
    if (current is None or not _s()._vmon_finder_front(current, "Desktop")
            or current.raw["windows"][current.front_index].get("ptr") != ptr
            or not _s()._vmon_file_open_enabled(current)):
        raise RuntimeError("private Unix context changed before Open")
    send("open", current, lambda: keyboard.key("super-o"))
    wait("private_unix_opened", fresh,
         lambda snap: snap is not None and _s()._vmon_finder_front(snap, "Unix"))



def _open_finder_path(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                      components: tuple[str, ...], *, vm_on: bool = False,
                      on_actionable_desktop=None, private_unix: bool = False,
                      qualified_navigation: bool = False):
    """Open a Finder path, returning its completed window on the qualified VM-off lane."""

    if qualified_navigation and (vm_on or private_unix):
        raise ValueError("qualified folder navigation requires the VM-off lifecycle lane")

    if private_unix:
        if vm_on or components != ("Unix",):
            raise RuntimeError("private Unix navigation is only the VM-off mount witness")
        return _s()._open_private_unix(runner, vnc, artifacts)

    # VM-on Finder can publish READY before its startup work services another
    # UIDUMP request. Wait for a fresh guest reply before sending shortcuts:
    # queued input during that gap can act on a later, different window.
    desktop_receipt = None
    if vm_on:
        desktop = _s()._vmon_wait_actionable_desktop(
            runner, vnc, artifacts, _s().time.monotonic() + _s().VMON_FINDER_UIDUMP_TIMEOUT)
        if on_actionable_desktop is not None:
            # READY can precede the W12 restoration/idle gap. Query only once
            # actionable Finder is authenticated, before the first disk input.
            desktop_receipt = on_actionable_desktop()
    elif qualified_navigation:
        _s()._settle_qualified_finder_desktop(runner, vnc, artifacts)
    else:
        # WHY (technical, #2883): UIDUMP is answered only from the guest's
        # SynchIdleTime hook, so a request made while Finder is busy waits for
        # its next idle. On v02.28 VM-off the productivity disk restores its
        # AppleWorks 6 / Applications windows after READY, and the guest then
        # runs nap-free for 4-27 s of wall time (GCLK nap_s flat). Host load
        # stretches that window. A single 10 s request that raised on its
        # first miss failed two app lanes at load5 > 10 while Ticks ran
        # (V-AW1, V-ST2). Use the VM-on branch's rule instead: short requests,
        # a live-runner check each round, and no key until a fresh reply
        # shows Finder is not frontmost on Desktop. Re-sending Cmd-W into an
        # unanswered gap could close a window queued after it.
        # WHY (plain): a busy but healthy Finder gets the full 60 s to answer.
        # Limit: the 60 s bound is unchanged. A guest that never idles still
        # fails, and the message says no reply arrived, not that it hung.
        deadline = _s().time.monotonic() + 60.0
        unanswered = False

        def verify():
            runner.verify(require_live=True)

        def read(*, timeout):
            nonlocal unanswered
            # Custody verification consumes the same 60s as Finder's reply.
            verify()
            remaining = deadline - _s().time.monotonic()
            if remaining <= 0:
                raise TimeoutError("Desktop settle deadline expired before read")
            try:
                snap = _s().uidump.snapshot(runner.dump_dir, timeout=min(timeout, remaining))
            except (TimeoutError, _s().uidump.SnapshotUnavailable):
                verify()
                unanswered = True
                raise
            verify()
            return snap

        def desktop_or_close(snap):
            nonlocal unanswered
            unanswered = False
            desktop = _s()._finder_front_is(runner, "Desktop", snap)
            if desktop:
                verify()
                return True

            # Resolving the transport method and verifying the slot may both
            # consume time. Admit only the bound raw call inside the action.
            key = vnc.key

            def close_before_deadline():
                if _s().time.monotonic() < deadline:
                    key("super-w")

            runner.action(close_before_deadline)
            _s().time.sleep(min(1.0, max(0.0, deadline - _s().time.monotonic())))
            return False

        try:
            _s().waits.wait_for_snapshot(
                read, desktop_or_close, step="photoshop_vmoff_desktop",
                timeout=max(0.0, deadline - _s().time.monotonic()),
                snapshot_timeout=3.0, poll=0, capture_bundle_on_failure=False,
                clock=_s().time.monotonic, sleep=_s().time.sleep,
            )
        except _s().waits.WaitTimeoutError as exc:
            message = ("Finder answered no UIDUMP request in the last part of the 60s "
                       "Desktop settle window" if unanswered else
                       "Finder UIDUMP did not settle to Desktop within 60s")
            raise RuntimeError(f"{message}: {exc}") from exc

    opened_window = None
    for component_index, component in enumerate(components):
        if vm_on and component_index == 0:
            # A matching Desktop may arrive after the slot changes hands.
            # Bind each read and recheck at each subsequent VNC dispatch.
            vnc = runner.guarded_client(vnc)
            with _s().uidump.lease_bound_snapshots(runner.verify):
                _s()._vmon_open_boot_volume(runner, vnc, artifacts, component, desktop)
            continue
        opened = False
        parent_title = "Desktop" if component_index == 0 else components[component_index - 1]
        parent_window = opened_window[1] if opened_window is not None else None
        evidence = None
        foreground_open = None
        refusals: list[str] = []
        last_timeout = None
        for attempt in range(3):
            if not qualified_navigation and attempt:
                try:
                    _s()._wait_for_finder_front(runner, parent_title, 5.0, refusals)
                except _s().waits.WaitTimeoutError as exc:
                    detail = " / ".join([*refusals, str(exc)])
                    raise RuntimeError(
                        f"Finder left parent {parent_title!r} while opening "
                        f"{component!r}: {detail}") from exc
            # Finder matches an icon incrementally. Avoid punctuation in a
            # displayed suffix such as "(Mac OS 9)", which can be interpreted
            # as command-key input by some classic keyboard layouts.
            selection_text = component.split(" (", 1)[0]
            if qualified_navigation:
                current, parent_window, selection_log = _s()._finder_input(
                    runner, vnc, parent_title,
                    lambda client: client.type_text(selection_text, delay=0.06),
                    window=parent_window, retry=evidence)
                if selection_log is None:
                    foreground_open = current
                    opened_window = (component, parent_window)
                    opened = True
                    break
                # Qualified navigation must reauthenticate before Open.
                _s().time.sleep(2.0)
                before_open, window, dispatch_log = _s()._finder_input(
                    runner, vnc, parent_title, lambda client: client.key("super-o"),
                    window=parent_window, retry=evidence)
                if dispatch_log is None:
                    foreground_open = before_open
                    opened_window = (component, window)
                    opened = True
                    break
                evidence = _s()._FinderOpenEvidence(before_open, dispatch_log, component)
                _s().time.sleep(3.0)
            else:
                # The VM-on boot-volume step may already have wrapped VNC.
                # Guard the underlying keyPress for every character and Open.
                raw = vnc
                if isinstance(vnc, LeaseBoundClient):
                    if vnc.runner is not runner:
                        raise LifecycleLeaseError("Finder keyboard belongs to another slot runner")
                    raw = vnc.client
                keyboard = raw.guarded_keyboard(runner)
                if vm_on or getattr(runner, "extra_env", {}).get("NS_UI_FOREGROUND_SNAPSHOT") == "1":
                    with _s().uidump.lease_bound_snapshots(runner.verify):
                        finder_mod.dispatch_open(
                            None, selection_text, parent_title=parent_title,
                            vnc=keyboard, dump_dir=runner.dump_dir, clear=False, timeout=30.0,
                            select_settle=_s().uidump.FINDER_SELECT_SETTLE,
                        )
                else:
                    # Legacy 9.2.1 lacks qualified menus. Retain the leased
                    # input path and require the independent target below.
                    _s().uidump.finder_open(keyboard, selection_text)
            stem = f"00-finder-path-{component_index}-{attempt}"
            if not qualified_navigation:
                try:
                    opened = _s()._wait_for_finder_front(runner, component, 10.0, refusals)
                except _s().waits.WaitTimeoutError as exc:
                    last_timeout = exc
                _s()._capture_state(vnc, runner.dump_dir, artifacts, stem)
            else:
                with _s().uidump.lease_bound_snapshots(runner.verify):
                    snap = _s()._capture_state(vnc, runner.dump_dir, artifacts, stem)
                if snap is not None:
                    log = runner.log_text()
                    # The transport can deliver Cmd-O before key() returns, so
                    # the Finder half of the observed pair can already be in the log.
                    target = _s()._finder_opened(_s()._app_suffix(log, dispatch_log), snap, component)
                    if target is not None and evidence.matches(log, int(target.win, 16), target.ticks):
                        opened_window = (target.title, int(target.win, 16))
                        opened = True
                        break
                deadline = _s().time.monotonic() + 10.0
                with _s().uidump.lease_bound_snapshots(runner.verify), _s().uidump.foreground_snapshots():
                    while (remaining := deadline - _s().time.monotonic()) > 0:
                        try:
                            snap = _s().uidump.snapshot(runner.dump_dir, timeout=min(2.0, remaining))
                        except (TimeoutError, CensusUnmeasured):
                            snap = None
                        if snap is not None:
                            window = evidence.current_target(runner.log_text(), snap)
                            if window is not None:
                                runner.verify()
                                if _s().time.monotonic() < deadline:
                                    foreground_open = snap
                                    opened_window = (component, window)
                                    opened = True
                                    break
                        _s().time.sleep(0.2)
            if opened:
                break
            if attempt < 2:
                _s().time.sleep(1.0 if qualified_navigation else 0.5)
        if not opened:
            message = f"Finder did not open path component {component!r}"
            if last_timeout is not None:
                detail = " / ".join([*refusals, str(last_timeout)])
                raise RuntimeError(f"{message}: {detail}") from last_timeout
            raise RuntimeError(message)
        if foreground_open is not None:
            (artifacts / f"{stem}-foreground.json").write_text(
                json.dumps(foreground_open.raw, indent=2, sort_keys=True) + "\n")
    return opened_window if qualified_navigation else desktop_receipt
