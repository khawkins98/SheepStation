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
    COHERENT_VMON_FINDER_TIMEOUT,
    DEFAULT_DISK,
    FILTER_FIXTURE_HOST,
    PHOTOSHOP,
    PHOTOSHOP_DIALOG_CLEAR_TIMEOUT,
    PRIVATE_TIFF_MAX_BYTES,
    PRIVATE_TIFF_NAME,
    PRIVATE_TIFF_ROOT_ENV,
    PROFILE,
    ReadinessUnmeasured,
    QuitCompletionUnmeasured,
    UNSHARP_ATTEMPTS,
    UNSHARP_SAMPLE_DELAYS,
    UNSHARP_SAMPLE_FRAMES,
    UNSHARP_SETTINGS,
    VMON_LAUNCH_EVIDENCE_INTERVAL,
    VMON_LAUNCH_EVIDENCE_LIMIT,
    VMON_PROCESS_POST_QUIT_TIMEOUT,
    VMON_PROCESS_PRE_QUIT_TIMEOUT,
    VMON_PROCESS_SAFETY_TIMEOUT,
    VMON_QUIT_OBSERVATION_TIMEOUT,
    _s,
)



def _prepare_private_tiff_root(*, vmon: bool) -> dict[str, object] | None:
    """Own one new, explicitly requested TIFF directory; never expose a host root."""
    raw = os.environ.get(_s().PRIVATE_TIFF_ROOT_ENV, "")
    if not raw:
        return None
    if (vmon or _s().PROFILE != "newworld-native-product-v0228" or
            os.environ.get("NS_E2E_PHOTOSHOP_FILTER") != "1" or
            os.environ.get("NS_E2E_PHOTOSHOP_USE") != "1" or
            os.environ.get("NS_E2E_PHOTOSHOP_CLEAN_DISK_OUTPUT") or
            os.environ.get("NS_E2E_PHOTOSHOP_FILTER_INSPECT")):
        raise RuntimeError("private TIFF sharing requires the supported profile and filter-use arm")
    root = Path(raw).expanduser()
    if not root.is_absolute() or root.resolve() != root or root == Path("/"):
        raise RuntimeError("private TIFF root must be absolute and contain no symlink/parent aliases")
    if root.exists() or root.is_symlink():
        raise RuntimeError("private TIFF root must not already exist")
    fixture = _s().FILTER_FIXTURE_HOST
    if (not os.environ.get("NS_E2E_PHOTOSHOP_FIXTURE") or
            fixture != root / _s().PRIVATE_TIFF_NAME or fixture.resolve() != fixture):
        raise RuntimeError("private TIFF fixture must be the unchanged-name direct child of its root")
    # mkdir is exclusive (no exist_ok), and 0700 is applied at creation. A
    # pre-existing directory is not ours, even if it currently looks empty.
    root.mkdir(mode=0o700)
    info = root.stat()
    return {"status": "REQUESTED", "root": str(root), "fixture": str(fixture),
            "root_device": info.st_dev, "root_inode": info.st_ino,
            "root_uid": info.st_uid, "sharing_overlay": "explicit --extfs private directory",
            "post_run_clone": "UNMEASURED: original disposable-clone cleanup is unchanged"}


def _seal_private_tiff(transport: dict[str, object]) -> None:
    root, fixture = Path(transport["root"]), Path(transport["fixture"])
    info, file_info = root.lstat(), fixture.lstat()
    if (not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or
            (info.st_dev, info.st_ino) != (transport["root_device"], transport["root_inode"]) or
            stat.S_IMODE(info.st_mode) != 0o700 or
            not stat.S_ISREG(file_info.st_mode) or file_info.st_uid != info.st_uid or
            file_info.st_nlink != 1 or
            fixture.resolve().parent != root or
            {item.name for item in root.iterdir()} != {_s().PRIVATE_TIFF_NAME} or
            not 0 < file_info.st_size <= _s().PRIVATE_TIFF_MAX_BYTES):
        raise RuntimeError("private TIFF ownership/containment/size changed before launch")
    transport.update(fixture_sha256=file_sha256(fixture), fixture_bytes=file_info.st_size)


def _private_tiff_engine_args(transport: dict[str, object] | None) -> tuple[str, ...]:
    return ("--extfs", str(transport["root"])) if transport is not None else ()


def _bind_private_tiff_launch(runner: SlotRunner, transport: dict[str, object]) -> None:
    binary, metadata, launch = _s()._validate_provenance(runner)
    expected_args = ["--mousebus", "adb", "--noclipboard", "true",
                     "--extfs", str(transport["root"])]
    if (launch.get("profile") != "newworld-native-product-v0228" or
            launch.get("timeout") != "360" or
            shlex.split(launch.get("args", "")) != expected_args or
            [value for value in launch.get("env", "").split()
             if value.startswith("NS_UI_FOREGROUND_SNAPSHOT=")] !=
            ["NS_UI_FOREGROUND_SNAPSHOT=1"] or
            [value for value in launch.get("env", "").split()
             if value.startswith("NS_UI_DIALOG_TEXT=")] != ["NS_UI_DIALOG_TEXT=1"]):
        raise RuntimeError("private TIFF launch lacks exact supported profile/timeout/engine argv")
    transport.update(status="LAUNCH_BOUND", launch_provenance={
        "binary": str(binary), "experiment": metadata, "launch": launch})


def _witness_private_tiff_unix(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                              transport: dict[str, object]) -> None:
    # Requested prefs are not an observed filesystem. Refuse the known missing
    # input before opening Photoshop, rather than spending its remaining slot.
    marker = "[EXTFS-NEWWORLD] install mounted"
    if transport.get("status") != "LAUNCH_BOUND" or marker not in runner.log_text().splitlines():
        raise RuntimeError("private TIFF launch has no actual ExtFS mount witness")
    witness_dir = artifacts / "private-tiff-unix"
    witness_dir.mkdir()
    _s()._open_finder_path(runner, vnc, witness_dir, ("Unix",), private_unix=True)
    snap = runner.action(lambda: _s().uidump.snapshot(runner.dump_dir, timeout=3.0))
    front = snap.front_window()
    if (not _s().uidump.qualified_finder_owner(snap) or front is None
            or front.title != "Unix" or not front.visible or not front.active):
        raise RuntimeError("private TIFF Unix window was not actually observed")
    (witness_dir / "unix.json").write_text(json.dumps(snap.raw, indent=2) + "\n")
    transport.update(status="UNIX_OBSERVED", mount_witness=marker,
                     unix_window={"snapshot": str(witness_dir / "unix.json"),
                                  "title": front.title, "nonce": snap.raw.get("nonce")})


def _private_tiff_walk(transport: dict[str, object] | None) -> tuple[str, ...]:
    if transport is None:
        return guest_walk(_s().FILTER_FIXTURE_HOST)
    # The same generator/filename/bytes are used. Only the explicitly shared
    # root changes where Unix starts; absolute host components must not leak
    # into this relative guest walk.
    return ("Unix", Path(transport["fixture"]).relative_to(transport["root"]).name)


def _wait_private_photoshop_window(runner: SlotRunner, artifacts: Path, *,
                                   title_contains: str, window_class: str | None,
                                   timeout: float, evidence_stem: str,
                                   baseline_vnc=None, baseline_record=None) -> uidump.Snapshot:
    """Observe this private journey throughout its original absolute deadline."""
    started = _s().time.monotonic()
    deadline = started + timeout
    observations: list[dict[str, object]] = []
    evidence = {"timeout_s": timeout, "title_contains": title_contains,
                "window_class": window_class, "observations": observations, "status": "WAITING"}
    destination = artifacts / f"{evidence_stem}.json"

    def persist():
        temporary = destination.with_suffix(".json.partial")
        temporary.write_text(json.dumps(evidence, indent=2) + "\n")
        temporary.replace(destination)

    try:
        while (remaining := deadline - _s().time.monotonic()) > 0:
            observation: dict[str, object] = {"started_s": _s().time.monotonic() - started}
            observations.append(observation)
            try:
                # Backend A can serialize another idle task's low-memory window
                # list while Photoshop is visible. Require current ownership,
                # and authenticate the exact lease around every guest query.
                def query():
                    # The lease check itself can consume the remainder. Do not
                    # start a new request with the earlier, now-stale budget.
                    query_remaining = deadline - _s().time.monotonic()
                    if query_remaining <= 0:
                        raise _s().ReadinessUnmeasured("private Photoshop observation deadline expired before query")
                    # Deliberately allow this ONE pending request the remaining
                    # original30s/20s phase, replacing the old per-request5s cap.
                    # Guest scheduling/delivery can outlast5s without exhausting
                    # readiness. An unknown completion still stops; only a
                    # completed refusal can license another nonce. This does not
                    # extend the phase or permit a late qualified observation.
                    observation["request_timeout_s"] = query_remaining
                    try:
                        return _s().uidump.snapshot(runner.dump_dir, timeout=observation["request_timeout_s"])
                    except _s().uidump.ForegroundBudgetExpired as exc:
                        # Return completed refusals through action() so its
                        # post-query lease verification still runs. Raising from
                        # the callback would skip that ownership boundary.
                        return exc
                with _s().uidump.foreground_snapshots():
                    result = runner.action(query)
                if isinstance(result, _s().uidump.ForegroundBudgetExpired):
                    raise result
                snap = result
            except _s().uidump.ForegroundBudgetExpired as exc:
                observation.update(status="FOREGROUND_BUDGET", nonce=exc.nonce,
                                   snapshot=exc.receipt)
                # Only this completed, nonce-stamped refusal is retryable. A
                # host timeout may leave a guest request outstanding; replacing
                # it would not establish serial observation or its completion.
            except TimeoutError as exc:
                observation.update(status="HOST_TIMEOUT", error=str(exc))
                raise _s().ReadinessUnmeasured(
                    "private Photoshop window observation timed out with request completion unknown") from exc
            else:
                observation.update(status="QUALIFIED", nonce=snap.raw.get("nonce"), snapshot=snap.raw)
                owner = snap.foreground_process
                if owner is None or not owner.named(_s().PHOTOSHOP.app):
                    raise _s().ReadinessUnmeasured("private Photoshop window has no qualified Photoshop owner")
                screen = snap.raw.get("screen", {})
                width, height = screen.get("width"), screen.get("height")
                matches = snap.find(title_contains=title_contains, window_class=window_class, visible=True)
                # Photoshop palettes can precede its active document in the
                # Window Manager list. List order is not focus authority, but a
                # background or malformed matching window cannot authorize input.
                if len(matches) == 1:
                    window = matches[0]
                    bounds = window.content_bounds
                    dimensions = (width, height, bounds.left, bounds.top, bounds.right, bounds.bottom)
                    valid = (all(type(value) is int for value in dimensions) and
                             0 <= bounds.left < bounds.right <= width and
                             0 <= bounds.top < bounds.bottom <= height)
                    if (window.active and not window.collapsed and not window.suspect and valid
                            and _s().time.monotonic() < deadline):
                        if baseline_vnc is not None:
                            if not isinstance(baseline_record, dict):
                                raise RuntimeError("private baseline observation has no result owner")
                            snap = _s()._observe_private_filter_baseline(
                                runner, baseline_vnc, artifacts, deadline, snap, baseline_record)
                        evidence["status"] = "MATCHED"
                        return snap
            finally:
                observation["finished_s"] = _s().time.monotonic() - started
            persist()
            remaining = deadline - _s().time.monotonic()
            if remaining > 0:
                _s().time.sleep(min(0.25, remaining))
        raise _s().ReadinessUnmeasured(
            f"private Photoshop window observation unavailable within {timeout:g}s: {title_contains}")
    except BaseException as exc:
        evidence.update(status="UNMEASURED" if isinstance(exc, _s().ReadinessUnmeasured) else "INTERRUPTED",
                        error=f"{type(exc).__name__}: {exc}")
        raise
    finally:
        evidence["elapsed_s"] = _s().time.monotonic() - started
        # Missing evidence refuses success, but must not replace a lease or
        # guest failure with an unrelated diagnostic I/O error.
        if sys.exc_info()[0] is None:
            persist()
            if evidence["status"] == "MATCHED" and _s().time.monotonic() >= deadline:
                evidence.update(status="UNMEASURED", error="final evidence write exceeded original window deadline")
                try:
                    persist()
                finally:
                    raise _s().ReadinessUnmeasured("private Photoshop window evidence exceeded original deadline")
        else:
            try:
                persist()
            except Exception:
                pass


class _PrivateFilterObservations:
    """One serial qualified observer, bounded by its caller's existing phase deadline."""

    def __init__(self, runner, artifacts: Path, deadline: float, stem: str):
        self.runner = runner
        self.deadline = deadline
        self.destination = artifacts / (stem + ".json")
        self.record = {"deadline_monotonic": deadline, "status": "OBSERVING", "observations": []}

    def persist(self):
        temporary = self.destination.with_suffix(".json.partial")
        temporary.write_text(json.dumps(self.record, indent=2) + "\n")
        temporary.replace(self.destination)

    def read(self, *, dialog_text=False):
        entry = {"started_monotonic": _s().time.monotonic()}
        self.record["observations"].append(entry)
        try:
            if not self.runner.is_running():
                raise RuntimeError("emulator exited during private Photoshop filter observation")

            def query():
                remaining = self.deadline - _s().time.monotonic()
                if remaining <= 0:
                    raise _s().ReadinessUnmeasured("private Photoshop phase deadline expired before query")
                # A busy synchronous filter may not service UI for several seconds.
                # Give this request the remaining ORIGINAL phase budget. Never
                # replace an uncompleted request after an arbitrary 5-second poll.
                entry["request_timeout_s"] = remaining
                try:
                    return _s().uidump.snapshot(self.runner.dump_dir, timeout=remaining)
                except _s().uidump.ForegroundBudgetExpired as exc:
                    # A completed refusal must return through action(), so its
                    # post-query exact-lease verification cannot be skipped.
                    return exc

            with _s().uidump.foreground_snapshots():
                if dialog_text:
                    with _s().uidump.dialog_text_snapshots():
                        reply = self.runner.action(query)
                else:
                    reply = self.runner.action(query)
            if isinstance(reply, _s().uidump.ForegroundBudgetExpired):
                entry.update(status="FOREGROUND_BUDGET", nonce=reply.nonce, snapshot=reply.receipt)
                return None
            entry.update(status="QUALIFIED", nonce=reply.raw.get("nonce"), snapshot=reply.raw)
            if _s().time.monotonic() >= self.deadline:
                entry["status"] = "LATE_REPLY"
                raise _s().ReadinessUnmeasured("private Photoshop observation arrived after its phase deadline")
            if reply.foreground_process is None or not reply.foreground_process.named(_s().PHOTOSHOP.app):
                raise _s().ReadinessUnmeasured("private Photoshop filter observation has no qualified Photoshop owner")
            return reply
        except TimeoutError as exc:
            entry.update(status="HOST_TIMEOUT", error=str(exc))
            raise _s().ReadinessUnmeasured(
                "private Photoshop filter request completion is unknown; no replacement request issued") from exc
        except BaseException as exc:
            entry.setdefault("status", "INTERRUPTED")
            entry["error"] = f"{type(exc).__name__}: {exc}"
            raise
        finally:
            entry["finished_monotonic"] = _s().time.monotonic()
            if sys.exc_info()[0] is None:
                self.persist()
                if _s().time.monotonic() >= self.deadline:
                    raise _s().ReadinessUnmeasured("private Photoshop observation evidence exceeded its phase deadline")
            else:
                try:
                    self.persist()
                except Exception:
                    pass

    def pause(self, seconds=0.25):
        remaining = self.deadline - _s().time.monotonic()
        if remaining > 0:
            _s().time.sleep(min(seconds, remaining))

    def terminal(self, status):
        self.record["status"] = status
        self.record["finished_monotonic"] = _s().time.monotonic()
        if sys.exc_info()[0] is None:
            self.persist()
            if status in ("COMPLETED", "DISCARDED") and _s().time.monotonic() >= self.deadline:
                self.record.update(status="UNMEASURED", error="final evidence write exceeded original phase deadline")
                try:
                    self.persist()
                finally:
                    raise _s().ReadinessUnmeasured("private Photoshop final evidence exceeded its phase deadline")
        else:
            try:
                self.persist()
            except Exception:
                pass


def _private_window_bounds_valid(snap, window):
    screen = snap.raw.get("screen", {})
    if not isinstance(screen, dict):
        return False
    b = window.content_bounds
    values = (screen.get("width"), screen.get("height"), b.left, b.top, b.right, b.bottom)
    return (all(type(value) is int for value in values)
            and 0 <= b.left < b.right <= values[0]
            and 0 <= b.top < b.bottom <= values[1])


def _private_fixture_windows(snap, *, visible=True):
    allowed = {_s().PRIVATE_TIFF_NAME, _s().PRIVATE_TIFF_NAME + " @ 6.25% (RGB)"}
    return [w for w in snap.find(visible=visible, window_class="document") if w.title in allowed]


def _private_filter_modal(snap):
    # Empty-titled palettes are ordinary Photoshop windows. Named progress,
    # filter dialogs and every visible alert remain blockers, irrespective of
    # whether they currently deactivate the document beneath them.
    return (snap.raw.get("modalActive") is not False
            or snap.raw.get("frontWindowIsDialogRecord") is not False
            or any(w.is_dialog or w.window_class in ("dialog", "alert")
                   for w in snap.find(visible=True)))


def _wait_private_filter_complete(runner, artifacts: Path, deadline: float):
    observations = _s()._PrivateFilterObservations(runner, artifacts, deadline, "09-filter-completion")
    progress_seen = False
    absent_since = None
    status = "INTERRUPTED"
    try:
        while _s().time.monotonic() < deadline:
            snap = observations.read()
            if snap is None:
                absent_since = None
                observations.pause()
                continue
            progress = bool(snap.find(title="Progress", visible=True))
            unsharp = bool(snap.find(title_contains="Unsharp Mask", visible=True))
            progress_seen = progress_seen or progress
            observations.record["progress_seen"] = progress_seen
            documents = _s()._private_fixture_windows(snap)
            allowed_titles = {_s().PRIVATE_TIFF_NAME, _s().PRIVATE_TIFF_NAME + " @ 6.25% (RGB)"}
            unknown_named_window = any(w.title and w.title not in allowed_titles
                                       for w in snap.find(visible=True))
            ready = (not progress and not unsharp and not _s()._private_filter_modal(snap)
                     and not unknown_named_window and len(documents) == 1 and documents[0].active
                     and not documents[0].collapsed and not documents[0].suspect
                     and _s()._private_window_bounds_valid(snap, documents[0]))
            if ready:
                now = _s().time.monotonic()
                # A Progress observation must precede this later, qualified
                # completion observation. Without Progress, preserve the old
                # two-second absence envelope, now made of qualified samples.
                if progress_seen or absent_since is not None and now - absent_since >= 2.0:
                    status = "COMPLETED"
                    return snap
                if absent_since is None:
                    absent_since = now
            else:
                absent_since = None
            observations.pause()
        status = "UNMEASURED"
        raise _s().ReadinessUnmeasured("private Unsharp completion unavailable within original filter deadline")
    except BaseException as exc:
        status = "UNMEASURED" if isinstance(exc, _s().ReadinessUnmeasured) else "INTERRUPTED"
        observations.record["error"] = f"{type(exc).__name__}: {exc}"
        raise
    finally:
        observations.terminal(status)


def _private_save_question_filename(text):
    # These complete English forms have one quoted document operand. Word
    # boundaries alone would wrongly accept "Other NewSheep Filter Bench.tif"
    # or a question naming several files. Unknown variants remain unsupported.
    # Preserve the operand bytes: collapsing whitespace inside quotes would
    # alias a different filename to the generated fixture.
    text = text.strip()
    patterns = (
        r'Save changes to (?:the Adobe Photoshop document )?"([^"\r\n]+)" before closing\?',
        r'Save changes to (?:the Adobe Photoshop document )?“([^“”\r\n]+)” before closing\?',
    )
    for pattern in patterns:
        match = re.fullmatch(pattern, text)
        if match is not None:
            return match.group(1)
    return None


def _private_discard_button(snap, dialog):
    if (snap.foreground_process is None or not snap.foreground_process.named(_s().PHOTOSHOP.app) or
            dialog is None or dialog is not snap.front_dialog() or
            not dialog.active or not dialog.visible or dialog.collapsed or
            dialog.suspect or not _s()._private_window_bounds_valid(snap, dialog)):
        return None
    # Only a live, resolved save question naming this exact fixture authorizes
    # its discard control. A generic No button in another prompt is unrelated.
    texts = _s().uidump.qualified_dialog_text(snap, dialog)
    if len(texts) == 1:
        text = texts[0]
    elif len(texts) == 2:
        # Actual Photoshop uses two disabled static items6/7. Join only the
        # measured complete prefix/operand layout, inserting ONE separator
        # outside the quoted filename. Never trim/collapse operand whitespace.
        first, second = snap.raw["dialogText"]["items"]
        a, b = first["rectLocal"], second["rectLocal"]
        if (texts[0] != "Save changes to the Adobe Photoshop document" or
                second["index"] != first["index"] + 1 or a[1] != b[1] or
                a[2] != b[0] or a[2]-a[0] != 16 or b[2]-b[0] != 16 or
                not re.fullmatch(r'(?:"[^"\r\n]+"|“[^“”\r\n]+”) before closing\?', texts[1])):
            return None
        text = texts[0] + " " + texts[1]
    else:
        return None
    if _s()._private_save_question_filename(text) != _s().PRIVATE_TIFF_NAME:
        return None
    b = dialog.content_bounds
    buttons = [item for item in dialog.items
               if item.type == "button" and item.actionable is True and item.enabled
               and item.hidden is False and item.on_screen is True and not item.dimmed
               and item.live_state == "live" and item.rect_source == "ControlRecord"
               and b.left <= item.rect.left < item.rect.right <= b.right
               and b.top <= item.rect.top < item.rect.bottom <= b.bottom]
    labels = {item.text for item in buttons}
    if "Cancel" not in labels or not labels.intersection({"Save", "Yes"}):
        return None
    discard = [item for item in buttons if item.text in ("Don't Save", "Don’t Save", "No")]
    return discard[0] if len(discard) == 1 else None


def _private_discard_gesture(vnc, center, deadline, evidence):
    """One bounded gesture; transport uncertainty always stops this workflow."""
    import math
    client = getattr(vnc, "_client", None)
    rpc_client = getattr(vnc, "_rpc", None)
    is_rpc = client is None and rpc_client is not None
    timeout_owner = rpc_client if is_rpc else client
    original_timeout = getattr(timeout_owner, "timeout", getattr(vnc, "_timeout", None) if is_rpc else None)
    if (type(original_timeout) not in (int, float) or not math.isfinite(original_timeout)
            or original_timeout <= 0):
        raise _s().ReadinessUnmeasured("private discard transport has no bounded per-RPC timeout")
    point = vnc.canvas_point(*center)
    record = {"scope": "host RPC observations, not serialized guest input proof", "rpcs": [],
              "press_issued": False, "release_confirmed": False, "release_uncertain": False}
    evidence["gesture"] = record
    pending = False
    release_confirmed = False

    def remaining(reserve=0.0):
        value = deadline - _s().time.monotonic() - reserve
        if value <= 0:
            raise _s().ReadinessUnmeasured("private discard gesture exhausted its original close deadline")
        return value

    def rpc(name, *args):
        nonlocal pending
        entry = {"method": name, "started_monotonic": _s().time.monotonic(), "status": "STARTED"}
        record["rpcs"].append(entry)
        timeout = min(original_timeout, remaining())
        entry["timeout_s"] = timeout
        if timeout_owner is not None and hasattr(timeout_owner, "timeout"):
            timeout_owner.timeout = timeout
        try:
            if is_rpc:
                if name == "mouseMove":
                    result = rpc_client.input_pointer(*args)
                elif name == "mouseDown":
                    result = rpc_client.input_button(0, 1)
                elif name == "mouseUp":
                    result = rpc_client.input_button(0, 0)
                else:
                    raise AttributeError(name)
            else:
                result = getattr(client, name)(*args)
            entry["status"] = "RETURNED"
            remaining()
            return result
        except TimeoutError as exc:
            pending = True
            entry.update(status="COMPLETION_UNKNOWN", error=str(exc))
            raise
        finally:
            if timeout_owner is not None and hasattr(timeout_owner, "timeout"):
                timeout_owner.timeout = original_timeout
            entry["finished_monotonic"] = _s().time.monotonic()

    try:
        remaining(3.35)
        rpc("mouseMove", *point)
        remaining(3.35)
        _s().time.sleep(3.0)
        remaining(0.35)
        record["press_issued"] = True
        rpc("mouseDown", 1)
        remaining(0.35)
        record["hold_started_monotonic"] = _s().time.monotonic()
        _s().time.sleep(0.35)
        record["hold_finished_monotonic"] = _s().time.monotonic()
        rpc("mouseUp", 1)
        release_confirmed = True
        record["release_confirmed"] = True
    except BaseException as primary:
        record["error"] = f"{type(primary).__name__}: {primary}"
        if record["press_issued"] and not release_confirmed:
            record["release_uncertain"] = True
            if deadline - _s().time.monotonic() > 0:
                try:
                    rpc("mouseUp", 1)
                    record["cleanup_release"] = "REQUEST_RETURNED; uncertain after primary failure"
                except BaseException as cleanup:
                    record["cleanup_release"] = f"UNMEASURED: {type(cleanup).__name__}: {cleanup}"
            else:
                record["cleanup_release"] = "NOT_ISSUED: original deadline exhausted"
        if isinstance(primary, TimeoutError):
            raise _s().ReadinessUnmeasured("private discard pointer RPC completion unknown; workflow stopped") from primary
        raise
    finally:
        if timeout_owner is not None and hasattr(timeout_owner, "timeout"):
            timeout_owner.timeout = original_timeout
        record["pending_rpc"] = pending
        record["finished_monotonic"] = _s().time.monotonic()


def _retain_private_prompt_refusal(runner, vnc, artifacts, deadline, observations):
    receipt = {"status": "NOT_ATTEMPTED", "reason": "phase budget exhausted"}
    observations.record["prompt_capture"] = receipt
    client = getattr(vnc, "_client", None)
    rpc_client = getattr(vnc, "_rpc", None)
    is_rpc = client is None and rpc_client is not None
    timeout_owner = rpc_client if is_rpc else client
    if timeout_owner is None or _s().time.monotonic() >= deadline:
        return
    import math
    previous = getattr(timeout_owner, "timeout", getattr(vnc, "_timeout", None) if is_rpc else None)
    if (type(previous) not in (int, float) or not math.isfinite(previous) or previous <= 0):
        receipt.update(status="CAPTURE_UNAVAILABLE", reason="existing console timeout is not a finite positive bound")
        return
    destination = artifacts / "10-filter-discard-refused.png"
    try:
        def capture():
            remaining = deadline - _s().time.monotonic()
            if remaining <= 0:
                return
            bounded = min(previous, remaining)
            if hasattr(timeout_owner, "timeout"):
                timeout_owner.timeout = bounded
            if is_rpc:
                vnc.capture(str(destination), timeout=bounded)
            else:
                vnc.capture(str(destination))
            receipt.update(status="RETAINED" if _s().time.monotonic() < deadline else "LATE",
                           frame=destination.name)
        runner.action(capture)
    except LifecycleLeaseError:
        raise
    except Exception as exc:
        receipt.update(status="CAPTURE_UNAVAILABLE", error=f"{type(exc).__name__}: {exc}")
    finally:
        if hasattr(timeout_owner, "timeout"):
            timeout_owner.timeout = previous


def _discard_private_filter_document(runner, vnc, artifacts: Path, deadline: float):
    observations = _s()._PrivateFilterObservations(runner, artifacts, deadline, "10-filter-discard")
    clicked = False
    status = "INTERRUPTED"
    try:
        while _s().time.monotonic() < deadline:
            snap = observations.read(dialog_text=True)
            if snap is None:
                observations.pause()
                continue
            dialog = snap.front_dialog()
            if dialog is not None:
                try:
                    discard = _s()._private_discard_button(snap, dialog)
                    if discard is None:
                        raise _s().ReadinessUnmeasured("private Photoshop close prompt is not an authenticated fixture save question")
                except CensusUnmeasured as exc:
                    # This is a completed optional text observation, not a Quit
                    # process-census endpoint. Preserve the cause without falsely
                    # classifying a missing prompt capability as census failure.
                    _s()._retain_private_prompt_refusal(runner, vnc, artifacts, deadline, observations)
                    raise _s().ReadinessUnmeasured("private Photoshop save-prompt text unavailable: " + str(exc)) from exc
                except _s().ReadinessUnmeasured:
                    # The UI request completed. Retain pixels only if a separate
                    # bounded capture returns; pixels cannot rescue text authority.
                    _s()._retain_private_prompt_refusal(runner, vnc, artifacts, deadline, observations)
                    raise
                if not clicked:
                    observations.record["discard_action"] = {
                        "nonce": snap.raw.get("nonce"), "text": discard.text,
                        "center": list(discard.rect.center), "scope": "qualified save prompt; lease-guarded click"}
                    observations.persist()
                    runner.action(lambda: _s()._private_discard_gesture(
                        vnc, discard.rect.center, deadline, observations.record["discard_action"]))
                    clicked = True
                    observations.pause(2.0)
                else:
                    observations.pause()
                continue
            if _s()._private_filter_modal(snap):
                raise _s().ReadinessUnmeasured("private Photoshop close exposed an unknown blocking custom dialog")
            named_documents = [w for w in snap.find(visible=True, window_class="document")
                               if w.title and w.title not in ("File Browser",)]
            if not _s()._private_fixture_windows(snap, visible=None) and not named_documents:
                # A click is not a close witness. Only a later fresh qualified
                # Photoshop snapshot with no fixture or blocking modal is one.
                status = "DISCARDED"
                return snap
            observations.pause()
        status = "UNMEASURED"
        raise _s().ReadinessUnmeasured("private Photoshop fixture absence unavailable within original close deadline")
    except BaseException as exc:
        status = "UNMEASURED" if isinstance(exc, _s().ReadinessUnmeasured) else "INTERRUPTED"
        observations.record["error"] = f"{type(exc).__name__}: {exc}"
        raise
    finally:
        observations.record["discard_click_issued"] = clicked
        observations.terminal(status)


def _observe_private_filter_baseline(runner, vnc, artifacts, deadline, initial, record):
    """One retained pair plus fresh input authority inside the ORIGINAL30s."""
    began = _s().time.monotonic()
    if deadline <= began:
        raise _s().ReadinessUnmeasured("private baseline has no original document budget remaining")
    record.update(status="UNMEASURED", tracker="#3081", reason="independent faithful render/pixel oracle unavailable",
                  scope="one qualified pre-context/frame pair; fresh post-context authorizes input, not pixels",
                  deadline_monotonic=deadline, max_pairs=1, previous_pair_cap=16, samples=[],
                  input_authority="PENDING")
    observations = _s()._PrivateFilterObservations(runner, artifacts, deadline, "06-baseline-context")
    evidence_path = artifacts / "06-baseline-render-evidence.json"

    def require_time(cause):
        if _s().time.monotonic() >= deadline:
            raise _s().ReadinessUnmeasured(cause)

    def qualified_context(snap):
        owner = snap.foreground_process
        if owner is None or not owner.named(_s().PHOTOSHOP.app):
            raise _s().ReadinessUnmeasured("private baseline lacks current qualified Photoshop owner")
        # Recheck the same raw receipt, including clean AF0. Geometry and an
        # attached owner object alone are not fresh foreground authority.
        nonce = snap.raw.get("nonce")
        if not isinstance(nonce, str) or re.fullmatch(r"[A-Za-z0-9_-]{1,64}", nonce) is None:
            raise _s().ReadinessUnmeasured("private baseline foreground nonce unavailable")
        raw_owner = _s().uidump.validate_foreground(snap.raw, nonce)
        if raw_owner.psn != owner.psn or not raw_owner.named(_s().PHOTOSHOP.app):
            raise _s().ReadinessUnmeasured("private baseline foreground receipt disagrees with owner")
        documents = _s()._private_fixture_windows(snap)
        if (len(documents) != 1 or documents[0].title != _s().PRIVATE_TIFF_NAME + " @ 6.25% (RGB)"
                or not documents[0].active or documents[0].collapsed or documents[0].suspect
                or not _s()._private_window_bounds_valid(snap, documents[0])
                or _s()._private_filter_modal(snap) or snap.find(title="Progress", visible=True)
                or snap.find(title_contains="Unsharp Mask", visible=True)):
            raise _s().ReadinessUnmeasured("private baseline lacks exact active fixture context before menu input")
        document = documents[0]
        pointer = document._d.get("ptr")
        screen = snap.raw.get("screen", {})
        if (not isinstance(pointer, str) or re.fullmatch(r"0x[0-9a-f]{8}", pointer) is None
                or not int(pointer, 16) or int(pointer, 16) % 2
                or type(screen.get("depth")) is not int or screen["depth"] not in (1, 2, 4, 8, 16, 32)):
            raise _s().ReadinessUnmeasured("private baseline window identity/screen depth unavailable")
        bounds = document.content_bounds
        return (owner.psn, pointer, document.title,
                (bounds.left, bounds.top, bounds.right, bounds.bottom), dict(screen))

    def persist():
        evidence_path.write_text(json.dumps(record, indent=2) + "\n")

    try:
        identity = qualified_context(initial)
        frame = artifacts / "06-baseline-00.png"
        context = artifacts / "06-baseline-00.json"
        sample = {"frame": frame.name, "context": context.name, "nonce": initial.raw.get("nonce"),
                  "context_scope": "qualified snapshot precedes capture; no joined-frame authority",
                  "viewport": dict(initial.find(title=identity[2], visible=True)[0]._d["contentBounds"]),
                  "zoom": "6.25%", "diagnostic_region": [69, 78, 340, 349],
                  "region_authority": "legacy pinned ROI; rendering fidelity unqualified",
                  "pixel_status": "UNMEASURED", "started_monotonic": _s().time.monotonic()}
        record["samples"].append(sample)

        def capture():
            remaining = deadline - _s().time.monotonic()
            if remaining <= 0:
                raise _s().ReadinessUnmeasured("private baseline deadline expired before framebuffer request")
            client = getattr(vnc, "_client", None)
            rpc_client = getattr(vnc, "_rpc", None)
            is_rpc = client is None and rpc_client is not None
            timeout_owner = rpc_client if is_rpc else client
            old_timeout = getattr(timeout_owner, "timeout", getattr(vnc, "_timeout", None) if is_rpc else None)
            if (type(old_timeout) not in (int, float) or not math.isfinite(old_timeout)
                    or old_timeout <= 0):
                raise _s().ReadinessUnmeasured("private baseline transport has no bounded RPC timeout")
            bounded = min(old_timeout, remaining)
            if timeout_owner is not None and hasattr(timeout_owner, "timeout"):
                timeout_owner.timeout = bounded
            sample["capture_timeout_s"] = bounded
            try:
                if is_rpc:
                    vnc.capture(str(frame), timeout=bounded)
                else:
                    vnc.capture(str(frame))
            except TimeoutError as exc:
                raise _s().ReadinessUnmeasured("private baseline framebuffer request completion unknown") from exc
            finally:
                if timeout_owner is not None and hasattr(timeout_owner, "timeout"):
                    timeout_owner.timeout = old_timeout
        runner.action(capture)
        require_time("private baseline capture exceeded original document deadline")
        with Image.open(frame) as image:
            image.load()
            if image.size != (identity[4]["width"], identity[4]["height"]):
                raise _s().ReadinessUnmeasured("private baseline framebuffer/context geometry disagrees")
            sample["frame_dimensions"] = list(image.size)
        context.write_text(json.dumps(initial.raw, indent=2) + "\n")
        sample["finished_monotonic"] = _s().time.monotonic()
        record.update(last_frame=frame.name, last_context=context.name)
        # Sixteen was an observation cap, never a requirement to consume the
        # remaining readiness budget. Retain this one pre-context/frame pair;
        # canonical06 must not silently become an unpaired post-capture read.
        shutil.copyfile(frame, artifacts / "06-filter-source.png")
        shutil.copyfile(context, artifacts / "06-filter-source.json")
        (artifacts / "06-filter-source.txt").write_text(initial.render() + "\n")
        require_time("private baseline pair persistence exceeded original document deadline")

        # The frame/pre-context pair is diagnostic only. Input needs a NEW
        # qualified observation after capture, within this same absolute budget.
        # A newer refusal/unknown reply cannot fall back to the earlier context.
        post = observations.read()
        if post is None:
            raise _s().ReadinessUnmeasured("private baseline post-capture foreground refused; no pre-context fallback")
        require_time("private baseline post-capture reply exceeded original document deadline")
        if post.raw.get("nonce") == initial.raw.get("nonce") or qualified_context(post) != identity:
            raise _s().ReadinessUnmeasured("private baseline post-capture authority changed context or reused nonce")
        authority = artifacts / "06-baseline-post-authority.json"
        authority.write_text(json.dumps(post.raw, indent=2) + "\n")
        record.update(post_authority=authority.name, post_nonce=post.raw.get("nonce"),
                      post_scope="fresh post-capture input authority; not frame/pixel qualification",
                      input_authority="QUALIFIED")
        return post
    except BaseException as exc:
        record.update(input_authority="REFUSED" if isinstance(exc, _s().ReadinessUnmeasured) else "INTERRUPTED",
                      error=f"{type(exc).__name__}: {exc}")
        raise
    finally:
        record["finished_monotonic"] = _s().time.monotonic()
        if sys.exc_info()[0] is None:
            persist()
            if _s().time.monotonic() >= deadline:
                record.update(input_authority="REFUSED", error="baseline final persistence exceeded original deadline")
                try:
                    persist()
                finally:
                    raise _s().ReadinessUnmeasured("private baseline evidence exceeded original document deadline")
        else:
            try:
                persist()
            except Exception:
                pass


def _witness_private_tiff_document(transport: dict[str, object], snap: uidump.Snapshot,
                                  artifacts: Path) -> None:
    # Photoshop's palettes can be first in the Window Manager list while its
    # real TIFF document remains active (retained 06-filter-source, index 13).
    # Require the unique named active document, not a palette's empty title.
    # Accept the exact basename or the exact decoration observed on this
    # 4096x4096 RGB fixture (06-filter-source). Prefix matching would also
    # authorize a different file such as ".tif.backup"; unknown zoom/mode or
    # appended title text needs its own evidence, not a broader parser.
    allowed_titles = {_s().PRIVATE_TIFF_NAME, _s().PRIVATE_TIFF_NAME + " @ 6.25% (RGB)"}
    documents = [window for window in snap.find(
        visible=True, window_class="document") if window.title in allowed_titles]
    if (transport.get("status") != "UNIX_OBSERVED" or len(documents) != 1 or
            not documents[0].active or documents[0].collapsed):
        raise RuntimeError("private TIFF document open lacks actual Unix/document witnesses")
    document = documents[0]
    path = artifacts / "private-tiff-document.json"
    path.write_text(json.dumps(snap.raw, indent=2) + "\n")
    transport.update(status="DOCUMENT_OBSERVED", document_window={
        "snapshot": str(path), "title": document.title, "nonce": snap.raw.get("nonce")})


def _configure_unsharp_settings(vnc: Vnc, snapshot: uidump.Snapshot,
                                artifacts: Path, *, runner: SlotRunner | None = None) -> dict[str, str]:
    """Set explicit filter inputs before the scored boundary and OCR-check them."""
    expected = dict(_s().UNSHARP_SETTINGS)
    samples: list[dict[str, object]] = []
    matched = None
    started = _s().time.monotonic()
    diagnostics: dict[str, object] = {
        "status": "IN_PROGRESS", "started_monotonic": started,
        "operations": [], "guest_screen": snapshot.raw.get("screen", "UNMEASURED"),
        "target_mapping_scope": "pre-action projection, not serialized pointer-event evidence",
        "lease": "UNMEASURED", "configured_slot_timeout_s": getattr(runner, "timeout", "UNMEASURED"),
        # The lease's start predates the wrapper watchdog. It is an ownership
        # token, not its timer origin; adding 360 would invent a deadline.
        "slot_deadline": "UNMEASURED: watchdog timer origin is not published",
        "remaining_slot_s": "UNMEASURED",
    }
    if runner is not None:
        try:
            runner.guard.verify()
            diagnostics["lease"] = {"status": "AUTHENTICATED_AT_SETTINGS_ENTRY",
                                    "identity": runner.guard.identity.to_dict()}
        except Exception as exc:
            diagnostics["lease"] = f"UNMEASURED: {type(exc).__name__}: {exc}"

    def geometry():
        # Attribute reads only: no framebuffer RPC, geometry update or input.
        try:
            protocol = getattr(getattr(vnc, "_client", None), "protocol", None)
            return {"declared_guest": getattr(vnc, "_guest_geometry", None),
                    "protocol_dimensions": [getattr(protocol, "width", None),
                                            getattr(protocol, "height", None)]}
        except Exception as exc:
            return {"status": f"UNMEASURED: {type(exc).__name__}: {exc}"}

    def mapped_targets(*points):
        try:
            mapping = getattr(vnc, "canvas_point", None)
            return [list(mapping(*point)) for point in points] if mapping else "UNMEASURED"
        except Exception as exc:
            return f"UNMEASURED: {type(exc).__name__}: {exc}"

    def persist_partial():
        diagnostics["elapsed_s"] = _s().time.monotonic() - started
        try:
            _s()._write_unsharp_sampling_evidence(
                artifacts, expected, samples, matched=matched, diagnostics=diagnostics)
        except Exception as exc:
            # Added diagnostic I/O must not replace the original input/RPC/OCR
            # exception or change its terminal verdict. Existing final writes
            # below retain their original error behavior.
            diagnostics["partial_write_error"] = f"{type(exc).__name__}: {exc}"

    def observe(phase, action, **details):
        operation = {"phase": phase, "started_monotonic": _s().time.monotonic(),
                     "status": "IN_PROGRESS", "geometry": geometry(), **details}
        # Finite existing loops bound this list: three fields, three attempts,
        # eight samples each. It neither adds a retry nor extends the slot.
        diagnostics["operations"].append(operation)
        persist_partial()  # Retain the active operation before a blocking RPC.
        action_started = _s().time.monotonic()
        try:
            value = action()
            operation["status"] = "COMPLETE"
            return value
        except BaseException as exc:
            operation["status"] = "INTERRUPTED"
            operation["error"] = f"{type(exc).__name__}: {exc}"
            raise
        finally:
            ended = _s().time.monotonic()
            operation["elapsed_s"] = ended - operation["started_monotonic"]
            operation["action_elapsed_s"] = ended - action_started
            persist_partial()

    try:
        windows = snapshot.find(title="Unsharp Mask", visible=True)
        if len(windows) != 1 or not windows[0].active:
            raise RuntimeError("Unsharp Mask settings window was not uniquely active")
        bounds = windows[0].content_bounds
        diagnostics["dialog_content_bounds"] = {
            name: getattr(bounds, name) for name in ("left", "top", "right", "bottom")}
        screen = snapshot.raw.get("screen", {})
        if not isinstance(screen, dict):
            raise _s().ocr.OcrUnmeasured("Unsharp Mask requires known guest geometry")
        dimensions = (screen.get("width"), screen.get("height"))
        crop_box = (bounds.left, bounds.top, bounds.right, bounds.bottom)
        if (not all(type(value) is int and value > 0 for value in dimensions)
                or not all(type(value) is int for value in crop_box)
                or not (0 <= bounds.left < bounds.right <= dimensions[0]
                        and 0 <= bounds.top < bounds.bottom <= dimensions[1])):
            raise _s().ocr.OcrUnmeasured("Unsharp Mask requires an in-frame dialog and known guest geometry")
        # The field offsets and neutral parking margin were qualified only for
        # this measured content size. In-bounds alone is insufficient: a smaller
        # dialog can put its lower-right margin directly on Threshold's value.
        # Translation is allowed; another layout needs its own qualification.
        if (bounds.right - bounds.left, bounds.bottom - bounds.top) != (322, 393):
            raise _s().ocr.OcrUnmeasured("Unsharp Mask requires the qualified 322x393 dialog layout")
        declared = getattr(vnc, "_guest_geometry", None)
        known_geometry = geometry()
        protocol_dimensions = known_geometry.get("protocol_dimensions")
        if (protocol_dimensions != list(dimensions)
                or declared is not None and declared != dimensions):
            raise _s().ocr.OcrUnmeasured("Unsharp Mask requires matching unscaled guest and VNC geometry")
        parking_target = (bounds.right - 8, bounds.bottom - 8)
        if (not (bounds.left <= parking_target[0] < bounds.right
                 and bounds.top <= parking_target[1] < bounds.bottom)
                or mapped_targets(parking_target) != [list(parking_target)]):
            raise _s().ocr.OcrUnmeasured("Unsharp Mask pointer parking requires an unscaled in-dialog target")
        diagnostics["dialog_crop_bounds"] = list(crop_box)
        # Coordinates are relative to the observed dialog content bounds, not the
        # screen. Photoshop's custom controls are absent from classic UIDUMP.
        fields = (
            ("amount", 264, _s().UNSHARP_SETTINGS["amount"]),
            ("radius", 309, _s().UNSHARP_SETTINGS["radius"]),
            ("threshold", 355, _s().UNSHARP_SETTINGS["threshold"]),
        )
        # Authenticate every field before sending any input, not after an
        # earlier edit has already changed the dialog.
        if not all(bounds.left <= x < bounds.right and bounds.top <= y < bounds.bottom
                   for _name, dy, _value in fields
                   for x, y in ((bounds.left + 116, bounds.top + dy),
                                (bounds.left + 84, bounds.top + dy))):
            raise _s().ocr.OcrUnmeasured("Unsharp Mask settings fields were outside the observed dialog")
        def replace_field(dy: int, value: str) -> None:
            selection_start = (bounds.left + 116, bounds.top + dy)
            selection_end = (bounds.left + 84, bounds.top + dy)
            if not all(bounds.left <= point[0] < bounds.right
                       and bounds.top <= point[1] < bounds.bottom
                       for point in (selection_start, selection_end)):
                raise RuntimeError("Unsharp Mask settings geometry was out of bounds")
            # These are Photoshop-owned custom controls. Use the full NewWorld
            # convergence/sample cadence and select the complete text by dragging
            # right-to-left. Command-A is not reliable in these controls, while a
            # point click can leave a final persisted digit after the caret.
            observe("input-drag", lambda: vnc.held_drag(*selection_start, *selection_end),
                    field=next(name for name, offset, _value in fields if offset == dy),
                    guest_targets=[list(selection_start), list(selection_end)],
                    mapped_targets=mapped_targets(selection_start, selection_end))
            observe("input-type", lambda: vnc.type_text(value, delay=0.08), value=value)

        for _name, dy, value in fields:
            replace_field(dy, value)
        configured = artifacts / "08-unsharp-configured.png"
        # The field that holds focus carries the text caret, and the caret is drawn
        # merged into a single-digit glyph often enough that OCR reads the field as
        # blank (#779: six byte-identical blank Threshold reads while the retained
        # frames all showed a 0). One frame therefore cannot distinguish a dropped
        # keystroke from an obscured value, so sample several frames with no input
        # in between and let the caret blink out on its own. Retyping between
        # observations is what previously resynchronised the sampler to the phase
        # that fails; recovery input now happens only after a whole window of
        # frames agreed the field was unreadable.
        for attempt in range(1, _s().UNSHARP_ATTEMPTS + 1):
            diagnostics["attempt"] = attempt
            # The selection drag leaves the rendered pointer over Threshold's first
            # glyph. Actual over/away controls show that obstruction hiding the
            # zero. Move only the pointer to this dialog's observed blank margin
            # once after edits; keep the entire sampling window free of input.
            # Preserve the measured 3s convergence allowance from that control;
            # the transport's generic 0.2s default was not qualified here.
            observe("pointer-park", lambda: vnc.move(*parking_target, settle=3.0),
                    guest_targets=[list(parking_target)],
                    mapped_targets=mapped_targets(parking_target),
                    settle_s=3.0,
                    intervention="pointer motion only; no button, key or retype")
            window: list[dict[str, str]] = []
            for sample, delay in enumerate(_s().UNSHARP_SAMPLE_DELAYS, start=1):
                diagnostics["sample"] = sample
                observe("sample-delay", lambda: _s().time.sleep(delay), delay_s=delay)
                stem = f"08-unsharp-configured-attempt-{attempt}-sample-{sample}"
                frame = artifacts / f"{stem}.png"
                observe("capture", lambda: vnc.capture(str(frame)), frame=frame.name)
                crop = artifacts / f"{stem}-dialog.png"

                def crop_dialog():
                    try:
                        with Image.open(frame) as captured:
                            diagnostics["last_frame_dimensions"] = list(captured.size)
                            if captured.size != dimensions:
                                raise _s().ocr.OcrUnmeasured(
                                    "Unsharp Mask captured frame disagreed with authenticated guest geometry")
                            # Full-frame PSM11 drops Amount's value on the
                            # measured 640x480 layout. An unresized, lossless
                            # whole-dialog crop preserves all three fields from
                            # this one frame; it never combines OCR readings.
                            captured.crop(crop_box).save(crop)
                    except OSError as exc:
                        raise _s().ocr.OcrUnmeasured("Unsharp Mask captured frame could not be read") from exc

                observe("dialog-crop", crop_dialog, frame=frame.name, crop=crop.name,
                        crop_bounds=list(crop_box))
                text = observe("ocr", lambda: _s().ocr.read(crop, psm=11), frame=frame.name,
                               crop=crop.name, crop_bounds=list(crop_box))
                (artifacts / f"{stem}.ocr.txt").write_text(text)
                observed = _s()._parse_unsharp_settings(text)
                window.append(observed)
                samples.append({"attempt": attempt, "sample": sample,
                                "frame": frame.name, "crop": crop.name,
                                "crop_bounds": list(crop_box), "observed": observed})
                persist_partial()
                if observed == expected:
                    shutil.copyfile(frame, configured)
                    (artifacts / "08-unsharp-configured.ocr.txt").write_text(text)
                    _s()._write_unsharp_sampling_evidence(artifacts, expected, samples,
                                                     matched=samples[-1], diagnostics=diagnostics)
                    matched = samples[-1]
                    diagnostics["status"] = "MATCHED"
                    return dict(_s().UNSHARP_SETTINGS)
            if attempt == _s().UNSHARP_ATTEMPTS:
                # Do not send recovery input we will never observe: the guard is
                # about to fail, and a trailing keystroke would land next to the
                # scored boundary for no diagnostic value.
                break
            # Nothing in the window matched. OCR cannot distinguish a mistyped
            # value from a misread one; its readings only choose the existing
            # bounded recovery targets, never establish a guest-state failure.
            # If all fields only read blank/expected, re-enter the focused field.
            wrong = [(name, dy, value) for name, dy, value in fields
                     if any(observed[name] not in ("", value) for observed in window)]
            for _name, dy, value in (wrong or [fields[-1]]):
                replace_field(dy, value)
        _s()._write_unsharp_sampling_evidence(artifacts, expected, samples, matched=None,
                                         diagnostics=diagnostics)
        # The only witness here is OCR of Photoshop's custom controls, which classic UIDUMP cannot
        # read. OCR may confirm the typed values (the PASS path above still requires that match),
        # but a reading that never matches cannot tell a mistyped field from a misread one, so it
        # is unmeasured, not a guest FAIL (sse2e/ocr.py). The run still never passes.
        raise _s().ocr.OcrUnmeasured(
            f"Unsharp Mask settings did not normalize: expected={expected} "
            f"samples={[entry['observed'] for entry in samples]}")
    except BaseException as exc:
        diagnostics["status"] = "INTERRUPTED"
        diagnostics["error"] = f"{type(exc).__name__}: {exc}"
        raise
    finally:
        persist_partial()  # Also keep partials when settings never finish.


def _observe_vmon_app_phase(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                            since: int, timeout: float, phase_started: float,
                            evidence: dict[str, object], *,
                            first_modal: bool, census_accept=None,
                            phase_prefix: str | None = None) -> float | None:
    """Observe the opt-in VM-on wait without turning UI observations into a gate.

    APP and UIDUMP both require SynchIdleTime; VNC does not. W15 kept executing
    after its last completed idle, so an APP timeout alone cannot establish a
    Photoshop hang. Keep one request pending until its matching reply arrives:
    replacing timed-out requests would discard a slow guest's eventual reply.
    """
    started = _s().time.monotonic()
    deadline = started + timeout
    dump_dir = Path(runner.dump_dir)
    request_path = dump_dir / "ns_ui.req"
    frames: list[dict[str, object]] = []
    requests: list[dict[str, object]] = []
    prefix = phase_prefix or ("02-first-modal" if first_modal else "05-quit")
    evidence.update({
        "acceptance": ("APP Adobe Photoshop modal=1 only" if first_modal else
                       "none; process exit witness unavailable"),
        "scope": "diagnostic; UIDUMP delivery requires guest idle, not app progress",
        "interval_s": _s().VMON_LAUNCH_EVIDENCE_INTERVAL,
        "periodic_limit": _s().VMON_LAUNCH_EVIDENCE_LIMIT,
        "frames": frames, "requests": requests,
    })
    if census_accept is not None:
        evidence.update(acceptance="complete nonce-bound Process Manager census contract",
                        scope="sequential guest queries; live trap safety not inferred from fixtures")
    pending: dict[str, object] | None = None
    pending_query: _s().uidump.ProcessCensusRequest | None = None
    next_capture = started
    elapsed = None
    timed_out = "FIRST_MODAL_TIMEOUT" if first_modal else "QUIT_COMPLETION_UNMEASURED"
    outcome = timed_out
    app_cursor = since
    if not first_modal:
        evidence.update(app_events=[], app_events_total=0, app_events_dropped=0,
                        app_scope="logged current-process changes; silence does not prove exit",
                        finder_context_events=0, photoshop_context_events=0,
                        photoshop_modal_events=0)

    def save() -> None:
        (artifacts / f"{prefix}-evidence.json").write_text(
            json.dumps(evidence, indent=2, sort_keys=True) + "\n")

    def capture(label: str) -> None:
        frame: dict[str, object] = {
            "path": f"{prefix}-{label}.png",
            "requested_elapsed_s": _s().time.monotonic() - phase_started,
        }
        try:
            vnc.capture(str(artifacts / str(frame["path"])))
            frame["status"] = "CAPTURED"
        except LifecycleLeaseError:
            raise
        except Exception as exc:
            # A failed frame must not hide the APP outcome, but a lease refusal
            # must propagate so evidence from another guest is never admitted.
            frame.update(status="CAPTURE_UNAVAILABLE", error=str(exc))
        frame["completed_elapsed_s"] = _s().time.monotonic() - phase_started
        frames.append(frame)

    def poll_reply() -> None:
        nonlocal pending, pending_query, elapsed, outcome
        if pending is None:
            return
        if pending_query is not None:
            runner.verify()
            try:
                reply = pending_query.poll()
            except (OSError, ValueError) as exc:
                runner.verify()
                # Preserve malformed bytes too; they cannot become an empty
                # census or disappear into a generic UI-service timeout.
                for source in ("ns_ui.done", "ns_ui.A.json"):
                    if (dump_dir / source).is_file():
                        shutil.copy2(dump_dir / source,
                                     artifacts / f"{pending['artifact_stem']}-{source}.invalid")
                runner.verify()
                pending.update(status="REPLY_REFUSED", error=str(exc))
                raise CensusUnmeasured(f"malformed process census reply: {exc}") from exc
            runner.verify()
            if reply is None:
                return
            done, data = reply
        else:
            try:
                done = json.loads((dump_dir / "ns_ui.done").read_text())
                data = json.loads((dump_dir / "ns_ui.A.json").read_text())
            except (OSError, ValueError):
                return
        # A matching sentinel with an old payload is not a fresh snapshot.
        if (not isinstance(done, dict) or not isinstance(data, dict) or
                done.get("nonce") != pending["nonce"] or
                data.get("nonce") != pending["nonce"]):
            return
        runner.verify()
        stem = str(pending["artifact_stem"])
        (artifacts / f"{stem}.json").write_text(json.dumps(data, indent=2) + "\n")
        (artifacts / f"{stem}.done.json").write_text(json.dumps(done) + "\n")
        pending.update(status="SERVICED", ticks=data.get("ticks"),
                       completed_elapsed_s=_s().time.monotonic() - phase_started)
        serviced = pending
        nonce = str(pending["nonce"])
        pending = None
        pending_query = None
        capture(f"reply-{len(requests):02d}")
        if census_accept is not None:
            try:
                accepted = census_accept(Census.parse(data, nonce))
            except CensusUnmeasured as exc:
                serviced.update(validation="REFUSED", error=str(exc))
                raise
            serviced["validation"] = "ACCEPTED" if accepted else "COMPLETE_WAITING"
            if accepted:
                elapsed = _s().time.monotonic() - started
                outcome = "PROCESS_CENSUS_ACCEPTED"
        save()

    try:
        while _s().time.monotonic() < deadline:
            if not runner.is_running():
                outcome = "GUEST_EXITED"
                break
            runner.verify()
            poll_reply()
            if elapsed is not None:
                break
            log = runner.log_text()
            lines = log.splitlines()
            # Concurrent file reads can end inside a printed APP line. Keep
            # that line behind the cursor until its newline arrives.
            if log and not log.endswith("\n"):
                lines = lines[:-1]
            for line in lines[app_cursor:]:
                event = _s().observe.parse_app(line)
                if event is None:
                    continue
                if not first_modal:
                    # CurApName names the current cooperative process. Neither
                    # a Finder context nor four non-Photoshop events proves that
                    # Photoshop exited; preserve them without scoring absence.
                    evidence["app_events_total"] += 1
                    evidence["finder_context_events"] += int(event.app == "Finder")
                    photoshop = "Adobe Photoshop" in event.app
                    evidence["photoshop_context_events"] += int(photoshop)
                    evidence["photoshop_modal_events"] += int(photoshop and event.modal)
                    if len(evidence["app_events"]) < _s().VMON_LAUNCH_EVIDENCE_LIMIT:
                        evidence["app_events"].append({
                            "line": line, "observed_elapsed_s": _s().time.monotonic() - phase_started})
                    else:
                        evidence["app_events_dropped"] += 1
                elif "Adobe Photoshop" in event.app and event.modal:
                    elapsed = _s().time.monotonic() - started
                    evidence["app_witness"] = line
                    outcome = "APP_FIRST_MODAL_OBSERVED"
                    break
            app_cursor = len(lines)
            if elapsed is not None:
                break
            now = _s().time.monotonic()
            if (now >= next_capture and
                    evidence.get("periodic_frames", 0) < _s().VMON_LAUNCH_EVIDENCE_LIMIT):
                ordinal = int(evidence.get("periodic_frames", 0)) + 1
                capture(f"wait-{ordinal:02d}")
                evidence["periodic_frames"] = ordinal
                next_capture = _s().time.monotonic() + _s().VMON_LAUNCH_EVIDENCE_INTERVAL
                if (pending is None and not request_path.exists() and
                        _s().time.monotonic() < deadline):
                    query = (_s().uidump.ProcessCensusRequest(dump_dir)
                             if census_accept is not None else None)
                    nonce = query.nonce if query is not None else uuid.uuid4().hex
                    request = (query.request if query is not None else
                               {"nonce": nonce, "backends": ["A"], "screenshot": False})
                    stem = f"{prefix}-ui-{len(requests) + 1:02d}"
                    (artifacts / f"{stem}.request.json").write_text(json.dumps(request) + "\n")
                    if query is not None:
                        runner.verify()
                        try:
                            query.submit()
                        except OSError as exc:
                            raise CensusUnmeasured(f"census request publication refused: {exc}") from exc
                        runner.verify()
                    else:
                        temporary = dump_dir / f".ns_ui.req.{nonce}.tmp"
                        temporary.write_text(json.dumps(request))
                        runner.verify()
                        os.replace(temporary, request_path)
                    pending_query = query
                    pending = {"nonce": nonce, "artifact_stem": stem, "status": "PENDING",
                               "requested_elapsed_s": _s().time.monotonic() - phase_started}
                    requests.append(pending)
                save()
            _s().time.sleep(min(0.25, max(0.0, deadline - _s().time.monotonic())))
        if elapsed is None and outcome == timed_out:
            # Preserve the actual terminal screen while VNC is still connected.
            runner.verify()
            poll_reply()
            capture("timeout" if first_modal else "final")
        elif census_accept is not None:
            runner.verify()
            capture("final")
        return elapsed
    except Exception as exc:
        outcome = "OBSERVATION_ABORTED"
        evidence["error"] = str(exc)
        if isinstance(exc, CensusUnmeasured):
            # Fail closed while retaining terminal pixels before teardown.
            runner.verify()
            capture("final")
        raise
    finally:
        if pending is not None:
            if pending.get("status") == "PENDING":
                pending["status"] = "UI_REQUEST_UNSERVICED"
            pending["observed_until_elapsed_s"] = _s().time.monotonic() - phase_started
            # Remove only our unconsumed request before dialog servicing starts.
            # A consumed request may still finish; nonce checks isolate its reply.
            try:
                request = json.loads(request_path.read_text())
                if isinstance(request, dict) and request.get("nonce") == pending["nonce"]:
                    request_path.unlink()
            except (OSError, ValueError):
                pass
        evidence["outcome"] = outcome
        evidence["ui_service"] = (
            pending["status"] if pending is not None else
            "SERVICED" if requests else "NOT_REQUESTED")
        evidence["ended_elapsed_s"] = _s().time.monotonic() - phase_started
        save()


def _collect_process_census(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                            evidence: dict, prefix: str, timeout: float,
                            accept) -> None:
    elapsed = _s()._observe_vmon_app_phase(
        runner, vnc, artifacts, _s().scenario._nlines(runner), timeout, _s().time.monotonic(),
        evidence, first_modal=False, census_accept=accept, phase_prefix=prefix)
    if elapsed is None:
        raise CensusUnmeasured(f"{prefix}: complete process census unavailable within {timeout}s")


def _process_census_safety(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                           evidence: dict) -> QuitWitness:
    witnesses = []

    def accept(census):
        witnesses.append(QuitWitness(census, _s().PHOTOSHOP.app))
        return True

    evidence["live_trap_return"] = "UNMEASURED"
    _s()._collect_process_census(runner, vnc, artifacts, evidence, "00-process-safety",
                            _s().VMON_PROCESS_SAFETY_TIMEOUT, accept)
    # This marks only an actual returned safety request on this arm. Unit tests
    # exercise the transition with fake files and do not certify a guest run.
    evidence["live_trap_return"] = "COMPLETE_REPLY_OBSERVED"
    (artifacts / "00-process-safety-evidence.json").write_text(
        json.dumps(evidence, indent=2, sort_keys=True) + "\n")
    return witnesses[0]


def _wait_vmon_first_modal(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                           since: int, timeout: float, phase_started: float,
                           evidence: dict[str, object]) -> float | None:
    return _s()._observe_vmon_app_phase(
        runner, vnc, artifacts, since, timeout, phase_started, evidence, first_modal=True)


def _dismiss_default_color_dialog(runner: SlotRunner, vnc: Vnc,
                                  artifacts: Path, since: int,
                                  on_first_modal=None,
                                  phase_started: float | None = None,
                                  vm_on: bool = False,
                                  launch_evidence: dict[str, object] | None = None
                                  ) -> dict[str, float | int]:
    if phase_started is None:
        phase_started = _s().time.monotonic()
    # Exact per-instruction attribution can make this phase many times slower
    # than the product path. Keep the correctness gate strict by default while
    # allowing an explicitly diagnostic run to finish collecting its evidence.
    launch_timeout = float(os.environ.get(
        "NS_E2E_PHOTOSHOP_LAUNCH_TIMEOUT", "75"))
    if vm_on:
        elapsed = _s()._wait_vmon_first_modal(
            runner, vnc, artifacts, since, launch_timeout, phase_started,
            launch_evidence if launch_evidence is not None else {})
    else:
        elapsed = _s().scenario._await_since(
            runner, since,
            lambda event: "Adobe Photoshop" in event.app and event.modal,
            launch_timeout, "Photoshop default-color dialog")
    if elapsed is None:
        if vm_on:
            raise RuntimeError(
                "Photoshop first-modal APP witness was not observed; "
                "see 02-first-modal-evidence.json for UI service and terminal pixels")
        raise RuntimeError("Photoshop did not reach its default-color dialog")
    first_modal_s = _s().time.monotonic() - phase_started
    if on_first_modal is not None:
        on_first_modal(first_modal_s)
    flushes_before_first_modal = runner.log_text().count("JIT cache flush")
    actions = 0
    color_seen = False
    clipboard_warnings = 0
    last_action = 0.0

    deadline = _s().time.monotonic() + _s().PHOTOSHOP_DIALOG_CLEAR_TIMEOUT
    app_ready = object()

    flushes_before_ready = 0

    def ready_from_log():
        nonlocal flushes_before_ready
        log = runner.log_text()
        events = [event for event in (
            _s().observe.parse_app(line) for line in log.splitlines()[since:]
        ) if event is not None]
        if events and "Adobe Photoshop" in events[-1].app and not events[-1].modal:
            flushes_before_ready = log.count("JIT cache flush")
            return True
        return False

    def read(*, timeout):
        runner.verify()
        if ready_from_log():
            runner.verify()
            return app_ready
        runner.verify()
        remaining = deadline - _s().time.monotonic()
        if remaining <= 0:
            raise TimeoutError("launch-dialog deadline expired before read")
        try:
            snap = _s().uidump.snapshot(runner.dump_dir, timeout=min(timeout, remaining))
        except (_s().uidump.SnapshotUnavailable, TimeoutError):
            runner.verify()
            raise
        runner.verify()
        return snap

    def clear(snap):
        nonlocal actions, color_seen, clipboard_warnings, last_action
        if snap is app_ready:
            return _s().time.monotonic() < deadline
        dialog = snap.front_dialog()
        if dialog is None:
            return None
        text = " ".join(item.text for item in dialog.items).lower()
        action = None
        if _s().file_dialog.find_button(dialog, "No", require_actionable=False) is not None:
            action = "color-defaults"
            if not color_seen:
                _s()._capture_state(vnc, runner.dump_dir, artifacts, "03-color-dialog")
                color_seen = True
        elif _s().file_dialog.find_button(dialog, "Ignore Profile", require_actionable=False) is not None:
            action = "ignore-monitor-profile"
        elif ("could not import the clipboard" in text
              and "unexpected end-of-file" in text
              and _s().file_dialog.find_button(dialog, "OK", require_actionable=False) is not None):
            action = "clipboard-eof"
            clipboard_warnings += 1
            _s()._capture_state(vnc, runner.dump_dir, artifacts, "04-clipboard-warning")
        else:
            raise RuntimeError(
                f"unexpected Photoshop launch dialog {dialog.title!r}: "
                f"{[(item.type, item.text) for item in dialog.items]}")
        now = _s().time.monotonic()
        if action is not None and now - last_action >= 0.75:
            if action == "ignore-monitor-profile":
                _s()._capture_state(vnc, runner.dump_dir, artifacts, "02-monitor-profile-warning")
            # Every accepted launch dialog has the intended safe action as its
            # default item. Return avoids an authentic-pointer traverse and is
            # robust when one modal was stacked behind another.
            press = getattr(getattr(vnc, "_client", None), "keyPress", None) or vnc.key

            def dispatch():
                nonlocal last_action, actions
                # A diagnostic capture or key lookup can outlast the modal.
                # Check the latest APP and lease before the resolved wire call.
                if ready_from_log():
                    return True
                runner.verify()
                at = _s().time.monotonic()
                if at < deadline:
                    press("enter")
                    last_action = at
                    actions += 1
                return False

            return runner.action(dispatch) and _s().time.monotonic() < deadline
        return False

    try:
        _s().waits.wait_for_snapshot(
            read, clear,
            step="photoshop_launch_dialogs",
            timeout=max(0.0, deadline - _s().time.monotonic()), snapshot_timeout=5.0,
            poll=0.25,
            guards_pipeline=None,
            alive=getattr(runner, "is_running", None),
            artifacts_dir=artifacts,
            capture_bundle_on_failure=False,
            clock=_s().time.monotonic,
            sleep=_s().time.sleep,
        )
    except _s().waits.GuestExitedError as exc:
        raise RuntimeError("emulator exited while dismissing Photoshop launch dialogs") from exc
    except _s().waits.WaitTimeoutError as exc:
        raise RuntimeError(f"Photoshop did not complete its bounded launch-dialog sequence: {exc}") from exc

    ready_s = _s().time.monotonic() - phase_started
    print(f"  [gate] Photoshop launch dialogs cleared: {ready_s:.1f}s", flush=True)
    return {
        "first_modal_s": first_modal_s,
        "dialogs_to_ready_s": ready_s - first_modal_s,
        "launch_dialog_actions": actions,
        "clipboard_warnings": clipboard_warnings,
        "flushes_before_first_modal": flushes_before_first_modal,
        "flushes_before_ready": flushes_before_ready,
    }


def _observe_vmon_quit(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                       evidence: dict[str, object],
                       process_witness: QuitWitness | None = None) -> float:
    """Submit one quit and retain evidence; no UI-only process-exit verdict.

    W16's screenshot showed Photoshop while the adjacent UIDUMP described an
    inactive Finder context. A current-process APP event or disappearance from
    that context's WindowList cannot establish termination. Until a complete
    process-lifetime witness is accepted, this diagnostic must stop before shutdown.
    """
    runner.verify()
    pre_started = _s().time.monotonic()
    vnc.capture(str(artifacts / "05-quit-before.png"))
    quit_bound = (_s().VMON_PROCESS_POST_QUIT_TIMEOUT if process_witness is not None
                  else _s().VMON_QUIT_OBSERVATION_TIMEOUT)
    evidence.update({
        "pre_frame": {"path": "05-quit-before.png", "requested_monotonic_s": pre_started,
                      "completed_monotonic_s": _s().time.monotonic()},
        "bound_s": quit_bound,
        "process_exit": "UNMEASURED",
        "shutdown": "NOT_ATTEMPTED",
    })
    if process_witness is not None:
        def accept_pre(census):
            process_witness.before_quit(census)
            return True

        _s()._collect_process_census(
            runner, vnc, artifacts, evidence.setdefault("pre_census", {}),
            "05-process-pre", _s().VMON_PROCESS_PRE_QUIT_TIMEOUT, accept_pre)
    since = _s().scenario._nlines(runner)
    runner.verify()
    started = _s().time.monotonic()
    action = {"key": "super-q", "submitted_monotonic_s": started,
              "submitted_epoch_s": _s().time.time(), "status": "SUBMITTING",
              "guest_consumption": "UNMEASURED"}
    evidence["action"] = action
    path = artifacts / "05-quit-evidence.json"
    path.write_text(json.dumps(evidence, indent=2, sort_keys=True) + "\n")
    # One transport action only. Missing idle/UI replies must not queue repeated
    # Cmd-Q or Return events behind a guest that is still processing the first.
    try:
        vnc.key("super-q")
    except Exception as exc:
        action.update(status="SUBMISSION_FAILED", error=str(exc))
        raise
    else:
        action.update(status="TRANSPORT_RETURNED", returned_monotonic_s=_s().time.monotonic())
    finally:
        path.write_text(json.dumps(evidence, indent=2, sort_keys=True) + "\n")
    elapsed = _s()._observe_vmon_app_phase(
        runner, vnc, artifacts, since, quit_bound, started,
        evidence, first_modal=False,
        census_accept=process_witness.after_quit if process_witness is not None else None)
    if process_witness is not None and elapsed is not None:
        evidence.update(process_exit="WITNESSED_ABSENT_TWICE",
                        shutdown="ELIGIBLE_SEPARATE_GATE",
                        post_quit_absent_censuses=process_witness.absent)
        path.write_text(json.dumps(evidence, indent=2, sort_keys=True) + "\n")
        return _s().time.monotonic() - started
    if process_witness is not None:
        raise CensusUnmeasured(
            "UNMEASURED: two complete advancing post-Quit censuses unavailable; "
            "see 05-quit-evidence.json; shutdown not attempted")
    if evidence["outcome"] == "GUEST_EXITED":
        raise RuntimeError("emulator exited during VM-on Photoshop Quit observation")
    raise _s().QuitCompletionUnmeasured(
        "UNMEASURED: Photoshop Quit completion lacks an authenticated process-exit witness; "
        "see 05-quit-evidence.json; shutdown not attempted")


def _quit_photoshop(runner: SlotRunner, vnc: Vnc, *, vm_on: bool = False,
                    artifacts: Path | None = None,
                    evidence: dict[str, object] | None = None,
                    process_witness: QuitWitness | None = None,
                    driver: UiDriver | None = None) -> float:
    if vm_on:
        if artifacts is None:
            raise ValueError("VM-on Quit observation requires an artifact directory")
        return _s()._observe_vmon_quit(runner, vnc, artifacts,
                                  evidence if evidence is not None else {}, process_witness)
    started = _s().time.monotonic()
    since = _s().scenario._nlines(runner)
    if driver is not None:
        timeout = 35.0
        # Pass app_name=None because Finder folder windows ("Adobe Photoshop 7")
        # remain open behind Photoshop; finder._finder_quit_settled would reject
        # an open folder window whose title matches app_name (#3557).
        try:
            with _s().uidump.foreground_snapshots():
                _s().finder_mod.quit_to_finder(
                    driver,
                    session=runner,
                    vnc=vnc,
                    app_name=None,
                    avoid_titles=("Unsharp Mask", "Progress", "New"),
                    save_policy="discard",
                    settle_frames=3,
                    timeout=timeout,
                    reissue_after=2.0,
                    max_reissues=12,
                    guards_pipeline=_s()._non_modal_guard_pipeline(),
                    clock=_s().time.monotonic,
                    sleep=_s().time.sleep,
                    qualified=True,
                )
        except _s().finder_mod.FinderQuitError as exc:
            raise RuntimeError("Photoshop did not settle away to Finder after repeated Cmd-Q") from exc
        except _s().waits.GuestExitedError as exc:
            raise RuntimeError("emulator exited while quitting Photoshop") from exc
        tail_lines = runner.log_text().splitlines()[since:]
        app_events = [
            ev for ln in tail_lines if (ev := _s().observe.parse_app(ln)) is not None
        ]
        if app_events and "Adobe Photoshop" in app_events[-1].app:
            remaining = timeout - max(0.0, _s().time.monotonic() - started)
            if remaining <= 0:
                raise RuntimeError("Photoshop did not settle away to Finder after repeated Cmd-Q")
            try:
                _s().waits.wait_for_app_event(
                    runner.log_text,
                    lambda ev: "Adobe Photoshop" not in ev.app,
                    cursor=since + len(tail_lines),
                    step="photoshop_quit_app_event",
                    timeout=remaining,
                    guards_pipeline=_s()._non_modal_guard_pipeline(),
                    session=runner,
                    alive=getattr(runner, "is_running", None),
                    artifacts_dir=artifacts,
                    capture_bundle_on_failure=artifacts is not None,
                    clock=_s().time.monotonic,
                    sleep=_s().time.sleep,
                )
            except _s().waits.GuestExitedError as exc:
                raise RuntimeError("emulator exited while quitting Photoshop") from exc
            except _s().waits.WaitTimeoutError as exc:
                raise RuntimeError("Photoshop did not settle away to Finder after repeated Cmd-Q") from exc
        elapsed = _s().time.monotonic() - started
        print(f"  [gate] Photoshop settled away to Finder: {elapsed:.1f}s", flush=True)
        return elapsed

    next_quit = started
    next_confirm = started

    def _quit_poll() -> tuple[float] | None:
        nonlocal next_quit, next_confirm
        now = _s().time.monotonic()
        events = [event for event in (
            _s().observe.parse_app(line) for line in runner.log_text().splitlines()[since:]
        ) if event is not None]
        recent = events[-4:]
        if (len(recent) == 4
                and not any("Adobe Photoshop" in event.app for event in recent)
                and any(event.app == "Finder" for event in recent)):
            elapsed = _s().time.monotonic() - started
            print(f"  [gate] Photoshop settled away to Finder: {elapsed:.1f}s", flush=True)
            # Wrap in a 1-tuple so elapsed == 0.0 remains truthy to waits.wait_until.
            return (elapsed,)
        # Cmd-Q can expose a Photoshop-owned save/confirm chain. Reissuing
        # Cmd-Q while that modal owns input cannot advance the quit. Answer the
        # default action first, matching the shared workload quit primitive;
        # the benchmark always operates on a disposable disk clone.
        photoshop_modal = any(
            "Adobe Photoshop" in event.app and event.modal for event in recent)
        if photoshop_modal and now >= next_confirm:
            vnc.key("enter")
            next_confirm = now + 2.0
            next_quit = max(next_quit, now + 1.0)
        elif not photoshop_modal and now >= next_quit:
            vnc.key("super-q")
            next_quit = now + 2.0
        return None

    try:
        elapsed, = _s().waits.wait_until(
            _quit_poll,
            step="photoshop_quit_to_finder",
            timeout=35.0,
            poll=0.2,
            guards_pipeline=None,
            alive=getattr(runner, "is_running", None),
            capture_bundle_on_failure=False,
            clock=_s().time.monotonic,
            sleep=_s().time.sleep,
        )
        return elapsed
    except _s().waits.GuestExitedError as exc:
        raise RuntimeError("emulator exited while quitting Photoshop") from exc
    except _s().waits.WaitTimeoutError as exc:
        raise RuntimeError("Photoshop did not settle away to Finder after repeated Cmd-Q") from exc


def _relaunch_to_first_ui(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                          ledger: bool, existing_client=None) -> dict[str, object]:
    """Measure a same-boot warm launch to its first non-modal Photoshop UI."""
    client = None
    profile_active = False
    evidence: dict[str, object] = {}
    since = _s().scenario._nlines(runner)
    # Select first so Finder input wakes the emulation thread and the scored
    # interval begins at the actual Open command, not filename typing.
    vnc.type_text(_s().PHOTOSHOP.app, delay=0.06)
    _s().time.sleep(_s().uidump.FINDER_SELECT_SETTLE)
    if ledger:
        if existing_client is None:
            client, start_stats = _start_profile(
                runner, on_wait=lambda: vnc.key("shift"))
        else:
            client = existing_client
            start_stats = _s().phase_profile.request_and_wait(
                client, _s().phase_profile.PROFILE_START, "active",
                on_wait=lambda: vnc.key("shift"))
        profile_active = True
        evidence["start_generation"] = start_stats.get("cache_generation", "")
    phase_started = _s().time.monotonic()
    vnc.key("super-o")
    try:
        _s().waits.wait_for_app_event(
            runner.log_text,
            lambda event: "Adobe Photoshop" in event.app and not event.modal,
            cursor=since,
            step="photoshop_relaunch_ui",
            timeout=75.0,
            poll=0.2,
            guards_pipeline=_s()._non_modal_guard_pipeline(),
            session=runner,
            alive=getattr(runner, "is_running", None),
            artifacts_dir=artifacts,
            capture_bundle_on_failure=True,
            clock=_s().time.monotonic,
            sleep=_s().time.sleep,
        )
    except _s().waits.WaitTimeoutError as exc:
        raise RuntimeError("Photoshop same-boot relaunch did not reach non-modal UI") from exc
    evidence["first_ui_s"] = _s().time.monotonic() - phase_started
    if profile_active and client is not None:
        stop_stats = _s().phase_profile.request_and_wait(
            client, _s().phase_profile.PROFILE_STOP, "frozen")
        frozen = json.loads(_s().phase_profile.read_frozen_profile(client))
        (artifacts / "jit-phase-relaunch.json").write_text(
            json.dumps(frozen, indent=2, sort_keys=True) + "\n")
        evidence.update({
            "stop_generation": stop_stats.get("cache_generation", ""),
            "generation_stable": frozen.get("generationStable", False),
            "semantic_boundary": "same-boot-first-nonmodal-ui",
        })
    _s()._capture_state(vnc, runner.dump_dir, artifacts, "06-relaunch-live")
    relaunch_driver = _s()._make_driver(runner, vnc, artifacts)
    evidence["quit_s"] = _s()._quit_photoshop(runner, vnc, artifacts=artifacts, driver=relaunch_driver)
    _s()._capture_state(vnc, runner.dump_dir, artifacts, "07-relaunch-quit")
    return evidence


def _exercise_document(runner: SlotRunner, vnc: Vnc, artifacts: Path,
                       binary: Path | None = None, *,
                       private_tiff: dict[str, object] | None = None) -> float | dict[str, object]:
    """Create, paint, and discard one document to cover more than app startup."""
    started = _s().time.monotonic()
    filter_fixture = os.environ.get("NS_E2E_PHOTOSHOP_FILTER") == "1"
    if filter_fixture:
        if not _s().FILTER_FIXTURE_HOST.is_file():
            raise RuntimeError(f"Photoshop filter fixture is absent: {_s().FILTER_FIXTURE_HOST}")
        # Photoshop may update metadata on a shared TIFF even when the document
        # is discarded. Bind the result to the freshly generated input before
        # the guest is allowed to open it.
        fixture_sha256 = file_sha256(_s().FILTER_FIXTURE_HOST)
        if private_tiff is not None and fixture_sha256 != private_tiff.get("fixture_sha256"):
            raise RuntimeError("private TIFF bytes changed between generation and document open")
        with Image.open(_s().FILTER_FIXTURE_HOST) as fixture_image:
            if fixture_image.size != (4096, 4096):
                raise RuntimeError(
                    f"unexpected Photoshop filter fixture size: {fixture_image.size}")
        if private_tiff is not None:
            private_tiff["decoded_rgb_before"] = _s()._decoded_tiff_rgb(_s().FILTER_FIXTURE_HOST)
    driver = _s()._make_driver(runner, vnc, artifacts) if private_tiff is None else None
    if os.environ.get("NS_E2E_PHOTOSHOP_OPEN_INSPECT") == "1" or filter_fixture:
        if _s().scenario._drive_until(
                runner, vnc, "super-o",
                lambda event: "Adobe Photoshop" in event.app and event.title == "Open",
                "Photoshop Open dialog", timeout=25.0, resend=2.0) is None:
            raise RuntimeError("Photoshop did not open its Open dialog")
        _s()._capture_state(vnc, runner.dump_dir, artifacts, "05-open-dialog")
        # Photoshop 7 uses a Navigation Services Open dialog where uidump observes
        # a Control Strip Extension overlay instead of Dialog Manager items; drive
        # Desktop/path selection with VNC typing on both public and private routes.
        vnc.key("super-d")
        _s().time.sleep(2.0)
        _s()._capture_state(vnc, runner.dump_dir, artifacts, "05-open-desktop")
        if filter_fixture:
            for component in _s()._private_tiff_walk(private_tiff):
                vnc.type_text(component, delay=0.06)
                _s().time.sleep(2.0)
                vnc.key("enter")
                _s().time.sleep(2.0)
            try:
                if private_tiff is not None:
                    document_snapshot = _s()._wait_private_photoshop_window(
                        runner, artifacts, title_contains=_s().FILTER_FIXTURE_HOST.stem,
                        window_class="document", timeout=30.0, evidence_stem="05-document-wait",
                        baseline_vnc=vnc, baseline_record=private_tiff.setdefault("render_evidence", {}))
                else:
                    assert driver is not None
                    document_snapshot = driver.wait_for_window(
                        title_contains=_s().FILTER_FIXTURE_HOST.stem,
                        window_class="document",
                        timeout=90.0,
                        guards_pipeline=_s()._non_modal_guard_pipeline(),
                    )
            except (_s().waits.WaitTimeoutError, TimeoutError) as exc:
                raise RuntimeError("Photoshop did not open the filter fixture") from exc
            source_settle: dict[str, object] | None = None
            if private_tiff is not None:
                _s()._witness_private_tiff_document(private_tiff, document_snapshot, artifacts)
            if private_tiff is None:
                source_settle = _s()._capture_settled_filter_canvas(
                    runner, vnc, artifacts, "06-filter-source")
            vnc.open_menu_and_capture(285, str(artifacts / "07-filter-menu.png"))
            vnc.open_submenu_and_capture(
                285, 305, 215, str(artifacts / "08-sharpen-menu.png"))
            if os.environ.get("NS_E2E_PHOTOSHOP_FILTER_INSPECT") == "1":
                vnc.key("super-w")
                if private_tiff is None:
                    assert driver is not None
                    driver.wait_for(
                        lambda s: not s.find(title_contains=_s().FILTER_FIXTURE_HOST.stem, visible=True),
                        step="photoshop_filter_inspect_close",
                        timeout=10.0,
                        poll=0.25,
                        guards_pipeline=_s()._non_modal_guard_pipeline(),
                        capture_bundle_on_failure=True,
                    )
                else:
                    _s().time.sleep(2.0)
                return _s().time.monotonic() - started
            if private_tiff is None:
                assert driver is not None
                try:
                    _s().menus.select_submenu(
                        driver,
                        "Filter",
                        "Sharpen",
                        "Unsharp Mask...",
                        settle=1.5,
                        enforce_guards=False,
                    )
                except (_s().menus.MenuSelectionError, AssertionError, ValueError):
                    # Fall back to the calibrated VNC submenu coordinates if
                    # Photoshop's menu telemetry omits the submenu geometry.
                    vnc.submenu_select(285, 305, 215, 520, 264, settle=1.5)
                vnc.capture(str(artifacts / "08-after-unsharp-select.png"))
                try:
                    unsharp_snapshot = driver.wait_for_window(
                        title_contains="Unsharp Mask",
                        timeout=20.0,
                        guards_pipeline=_s()._non_modal_guard_pipeline(),
                    )
                except (_s().waits.WaitTimeoutError, TimeoutError) as exc:
                    raise RuntimeError("Photoshop did not open Unsharp Mask") from exc
            else:
                vnc.submenu_select(285, 305, 215, 520, 264, settle=1.5)
                _s().time.sleep(2.0)
                vnc.capture(str(artifacts / "08-after-unsharp-select.png"))
                try:
                    unsharp_snapshot = _s()._wait_private_photoshop_window(
                        runner, artifacts, title_contains="Unsharp Mask",
                        window_class=None, timeout=20.0, evidence_stem="08-unsharp-wait")
                except TimeoutError as exc:
                    raise RuntimeError("Photoshop did not open Unsharp Mask") from exc
            _s()._capture_state(vnc, runner.dump_dir, artifacts, "08-unsharp-dialog")
            filter_settings = _s()._configure_unsharp_settings(
                vnc, unsharp_snapshot, artifacts, runner=runner)
            filter_contention_start = _host_contention_snapshot(
                {runner._emulator_pid()})
            filter_profile_enabled = _s()._filter_profile_requested()
            filter_profile_client = None
            filter_profile_result: dict[str, object] | None = None
            filter_profile_active = False
            if filter_profile_enabled:
                filter_profile_client, start_stats = _start_profile(runner)
                filter_profile_active = True
                filter_profile_result = {
                    "start_generation": start_stats.get("cache_generation", ""),
                    "start_epoch": start_stats["profile_applied_epoch"],
                    "semantic_boundary": "unsharp-progress-complete",
                }
            filter_sample_seconds = int(os.environ.get(
                "NS_E2E_PHOTOSHOP_FILTER_HOST_SAMPLE_SECONDS", "0"))
            filter_sample: _s().phase_profile.HostSample | None = None
            filter_sample_result: dict[str, object] | None = None
            if filter_sample_seconds:
                if binary is None:
                    raise RuntimeError(
                        "filter host sampling lacks validated emulator provenance")
                pid = runner._emulator_pid()
                process_command = _s().phase_profile.validate_emulator_pid(pid, binary)
                filter_sample = _s().phase_profile.HostSample.start(
                    pid, filter_sample_seconds, artifacts / "host-filter-sample.txt")
                filter_sample_result = {
                    "pid": pid,
                    "process_command": process_command,
                    "command": filter_sample.command,
                    "started_monotonic": filter_sample.started_monotonic,
                }
            if private_tiff is not None:
                filter_timeout = float(os.environ.get("NS_E2E_PHOTOSHOP_FILTER_TIMEOUT", "60"))
            filter_started = _s().time.monotonic()
            # Private completion owns one deadline from Enter, including input
            # latency. The legacy route retains its existing timer boundary.
            if private_tiff is not None:
                deadline = filter_started + filter_timeout
            vnc.key("enter")
            if private_tiff is None:
                filter_timeout = float(os.environ.get("NS_E2E_PHOTOSHOP_FILTER_TIMEOUT", "60"))
                deadline = _s().time.monotonic() + filter_timeout
            progress_seen = False
            absent_since: float | None = None
            try:
                if private_tiff is not None:
                    private_completion = _s()._wait_private_filter_complete(runner, artifacts, deadline)
                else:
                    def _filter_settled(snap: uidump.Snapshot) -> bool:
                        nonlocal progress_seen, absent_since
                        unsharp_visible = bool(
                            snap.find(title_contains="Unsharp Mask", visible=True))
                        progress_visible = bool(snap.find(title="Progress", visible=True))
                        progress_seen = progress_seen or progress_visible
                        if not unsharp_visible and not progress_visible:
                            if progress_seen:
                                return True
                            if absent_since is None:
                                absent_since = _s().time.monotonic()
                            elif _s().time.monotonic() - absent_since >= 2.0:
                                return True
                        else:
                            absent_since = None
                        return False

                    assert driver is not None
                    try:
                        driver.wait_for(
                            _filter_settled,
                            step="photoshop_unsharp_mask_complete",
                            timeout=max(0.1, deadline - _s().time.monotonic()),
                            poll=0.25,
                            snapshot_timeout=5.0,
                            guards_pipeline=_s()._non_modal_guard_pipeline(),
                            capture_bundle_on_failure=True,
                        )
                    except _s().guards.GuardTrippedError as exc:
                        raise RuntimeError(str(exc)) from exc
                    except _s().waits.GuestExitedError as exc:
                        raise RuntimeError(
                            "emulator exited while Unsharp Mask was running") from exc
                    except (_s().waits.WaitTimeoutError, TimeoutError) as exc:
                        # A synchronous Photoshop filter can monopolize the guest
                        # UI task longer than the introspection RPC timeout. That
                        # is evidence that work is still in flight until the
                        # overall deadline, as long as the slot wrapper remains alive.
                        if not runner.is_running():
                            raise RuntimeError(
                                "emulator exited while Unsharp Mask was running") from exc
                        raise RuntimeError(
                            f"Unsharp Mask did not complete within {filter_timeout:g}s") from exc
            except BaseException:
                if filter_sample is not None:
                    filter_sample.terminate()
                if filter_profile_active and filter_profile_client is not None:
                    try:
                        _s().phase_profile.request_and_wait(
                            filter_profile_client, _s().phase_profile.PROFILE_STOP, "frozen")
                    except Exception:
                        pass
                if filter_profile_client is not None:
                    filter_profile_client.close()
                raise
            filter_boundary = _s().time.monotonic()
            if filter_sample is not None:
                filter_sample.request_boundary_stop()
            if filter_profile_active and filter_profile_client is not None:
                stop_stats = _s().phase_profile.request_and_wait(
                    filter_profile_client, _s().phase_profile.PROFILE_STOP, "frozen")
                filter_profile_active = False
                frozen = json.loads(
                    _s().phase_profile.read_frozen_profile(filter_profile_client))
                (artifacts / "jit-filter-phase-profile.json").write_text(
                    json.dumps(frozen, indent=2, sort_keys=True) + "\n")
                assert filter_profile_result is not None
                filter_profile_result.update({
                    "stop_generation": stop_stats.get("cache_generation", ""),
                    "stop_epoch": stop_stats["profile_applied_epoch"],
                    "generation_stable": frozen.get("generationStable", False),
                    "elapsed_s": frozen.get("elapsedSeconds", 0.0),
                    "unique_blocks": frozen.get("uniqueBlocks", 0),
                    "total_entries": frozen.get("total", 0),
                })
                filter_profile_client.close()
                filter_profile_client = None
            filter_s = filter_boundary - filter_started
            if filter_sample is not None and filter_sample_result is not None:
                filter_sample.finish_boundary_stop()
                filter_sample_result["ended_monotonic"] = filter_sample.ended_monotonic
                filter_sample_result["semantic_boundary"] = "unsharp-progress-complete"
            filter_contention_end = _host_contention_snapshot(
                {runner._emulator_pid()})
            # Dialog dismissal precedes the final QuickDraw repaint. Keep the
            # scored boundary above, but validate only after the framebuffer
            # has converged to the completed document.
            pixel_evidence = None
            result_settle: dict[str, object] | None = None
            if private_tiff is not None:
                _s().time.sleep(5.0)
                try:
                    runner.action(lambda: vnc.capture(str(artifacts / "09-filter-result.png")))
                except TimeoutError as exc:
                    raise _s().ReadinessUnmeasured("private filter result framebuffer request completion unknown") from exc
                (artifacts / "09-filter-result.json").write_text(json.dumps(private_completion.raw, indent=2) + "\n")
                pixel_evidence = _s()._private_filter_pixel_evidence(
                    artifacts / "06-filter-source.png", artifacts / "09-filter-result.png")
                pixel_evidence["context_scope"] = "qualified completion snapshot precedes repaint delay and capture; not joined-frame authority"
            else:
                result_settle = _s()._capture_settled_filter_canvas(
                    runner, vnc, artifacts, "09-filter-result")
                with (
                    Image.open(artifacts / "06-filter-source.png") as before_image,
                    Image.open(artifacts / "09-filter-result.png") as after_image,
                ):
                    before = before_image.convert("RGB").crop(_s().FILTER_CANVAS_BOX)
                    after = after_image.convert("RGB").crop(_s().FILTER_CANVAS_BOX)
                    diff = ImageChops.difference(before, after)
                    stat = ImageStat.Stat(diff)
                    rms = (sum(value * value for value in stat.rms) / 3.0) ** 0.5
                    changed = sum(
                        1 for pixel in diff.get_flattened_data()
                        if any(channel for channel in pixel))
                    changed_fraction = changed / (diff.width * diff.height)
                if rms < 0.25 or changed_fraction < 0.001:
                    raise RuntimeError(
                        "Unsharp Mask completed without a qualified visible pixel change")
            if private_tiff is not None:
                vnc.key("super-w")
                _s().time.sleep(1.0)
                close_deadline = _s().time.monotonic() + 20.0
                _s()._discard_private_filter_document(runner, vnc, artifacts, close_deadline)
            else:
                assert driver is not None
                driver.key("super-w")
                close_snap = driver.wait_for(
                    lambda snap: (
                        snap.front_dialog() is not None
                        or not snap.find(title_contains="NewSheep Filter Bench", visible=True)
                    ),
                    step="photoshop_filter_document_close_or_prompt",
                    timeout=20.0,
                    poll=0.25,
                    snapshot_timeout=5.0,
                    guards_pipeline=_s()._non_modal_guard_pipeline(),
                    capture_bundle_on_failure=True,
                )
                dialog = close_snap.front_dialog()
                if dialog is not None:
                    discard = _s().file_dialog.find_button(
                        dialog, "Don't Save", "No", require_actionable=False,
                    )
                    if discard is None:
                        raise RuntimeError("filter document close lacked discard action")
                    vnc.held_click(*discard.rect.center)
                    driver.wait_for(
                        lambda s: (
                            s.front_dialog() is None
                            and not s.find(title_contains="NewSheep Filter Bench", visible=True)
                        ),
                        step="photoshop_filter_discard_dismissed",
                        timeout=15.0,
                        poll=0.25,
                        guards_pipeline=_s()._non_modal_guard_pipeline(),
                        capture_bundle_on_failure=True,
                    )
            workload_result: dict[str, object] = {
                "fixture": "NewSheep Filter Bench.tif",
                "fixture_sha256": fixture_sha256,
                "fixture_dimensions": [4096, 4096],
                "filter": "Unsharp Mask (explicit benchmark settings)",
                "settings": filter_settings,
                "filter_s": filter_s,
                "total_use_s": _s().time.monotonic() - started,
                "host_contention": {
                    "activity_start": filter_contention_start,
                    "activity_end": filter_contention_end,
                },
            }
            if private_tiff is not None:
                workload_result["pixel_evidence"] = pixel_evidence
                workload_result["endpoints"] = {
                    "settings": {"status": "STRICT_SAME_FRAME_SETTINGS_OBSERVED",
                                 "evidence": "08-unsharp-settings-sampling.json"},
                    "filter_dialog_completion": {"status": "QUALIFIED_COMPLETION_OBSERVED",
                                 "evidence": "09-filter-completion.json", "filter_mathematics": "UNMEASURED"},
                    "discard": {"status": "QUALIFIED_FIXTURE_ABSENCE_OBSERVED",
                                 "evidence": "10-filter-discard.json"}}
            else:
                workload_result.update(
                    pixel_rms=rms,
                    changed_fraction=changed_fraction,
                    source_settle=source_settle,
                    result_settle=result_settle,
                )
            if filter_sample_result is not None:
                workload_result["host_sample"] = filter_sample_result
            if filter_profile_result is not None:
                workload_result["jit_phase_profile"] = filter_profile_result
            return workload_result
        vnc.key("esc")
        if driver is not None:
            driver.wait_for(
                lambda s: s.front_dialog() is None,
                step="photoshop_open_inspect_dismiss",
                timeout=10.0,
                poll=0.25,
                guards_pipeline=_s()._non_modal_guard_pipeline(),
                capture_bundle_on_failure=True,
            )
        else:
            _s().time.sleep(2.0)
    if driver is None:
        driver = _s()._make_driver(runner, vnc, artifacts)
    if _s().scenario._drive_until(
            runner, vnc, "super-n",
            lambda event: "Adobe Photoshop" in event.app and event.title == "New",
            "Photoshop New document dialog", timeout=25.0, resend=2.0) is None:
        raise RuntimeError("Photoshop did not open its New document dialog")
    # Photoshop implements this as a custom document-class window rather than
    # a Dialog Manager dialog. UIDUMP can prove the window identity/bounds but
    # cannot enumerate its controls. The OK button occupies the top-right of
    # this Photoshop 7 window; address it relative to the observed bounds.
    snap = driver.wait_for_window(
        title="New",
        timeout=15.0,
        guards_pipeline=_s()._non_modal_guard_pipeline(),
    )
    matches = snap.find(title="New", visible=True)
    new_window = matches[0] if matches else None
    if new_window is None:
        raise RuntimeError("Photoshop logged the New window but UIDUMP found no visible window")
    _s()._capture_state(vnc, runner.dump_dir, artifacts, "05-new-document-dialog")
    bounds = new_window.content_bounds
    if bounds.right - bounds.left < 200 or bounds.bottom - bounds.top < 100:
        raise RuntimeError(f"unexpected Photoshop New window bounds: {bounds}")
    vnc.key("enter")
    created_started = _s().time.monotonic()
    try:
        snap = driver.wait_for_window(
            title_contains="Untitled-",
            timeout=10.0,
            guards_pipeline=_s()._non_modal_guard_pipeline(),
        )
        print(f"  [gate] Photoshop default document via Return: "
              f"{_s().time.monotonic() - created_started:.1f}s", flush=True)
    except (_s().waits.WaitTimeoutError, TimeoutError):
        print("  [gate] Photoshop default document via Return: TIMEOUT after 10s",
              flush=True)
        vnc.held_click(bounds.right - 49, bounds.top + 20)
        created_started = _s().time.monotonic()
        try:
            snap = driver.wait_for_window(
                title_contains="Untitled-",
                timeout=15.0,
                guards_pipeline=_s()._non_modal_guard_pipeline(),
            )
            print(f"  [gate] Photoshop default document via held click: "
                  f"{_s().time.monotonic() - created_started:.1f}s", flush=True)
        except (_s().waits.WaitTimeoutError, TimeoutError) as exc:
            raise RuntimeError("Photoshop did not create the default document") from exc
    documents = snap.find(title_contains="Untitled-", visible=True)
    document = documents[0] if documents else None
    new_still_visible = snap.find(title="New", visible=True)
    if (document is None or document.window_class != "document"
            or new_still_visible
            or document.content_bounds.right - document.content_bounds.left < 200
            or document.content_bounds.bottom - document.content_bounds.top < 150):
        raise RuntimeError(
            "UIDUMP did not prove a substantial Untitled document replacing New")
    # Reset foreground/background colors, then fill with the foreground color.
    # This is a real pixel mutation and exercises display/document paths without
    # relying on version-specific menu coordinates.
    vnc.key("d")
    # vncdotool names the classic Mac Backspace key "delete".
    vnc.key("alt-delete")
    fill_bounds = document.content_bounds
    if fill_bounds.right > fill_bounds.left and fill_bounds.bottom > fill_bounds.top:
        driver.wait_for_region_settle(
            (fill_bounds.left, fill_bounds.top, fill_bounds.right, fill_bounds.bottom),
            consecutive=2,
            step="photoshop_fill_document_settle",
            timeout=10.0,
            poll=0.25,
            guards_pipeline=_s()._non_modal_guard_pipeline(),
        )
    _s()._capture_state(vnc, runner.dump_dir, artifacts, "06-filled-document")

    # Photoshop's custom window list can transiently publish the document with
    # an empty title even while the immediately preceding independent snapshot
    # and screenshot show Untitled-1. Reuse the bounds from the gated creation
    # snapshot instead of turning that observer quirk into a false app failure.
    title = document.struct_bounds
    next_close = 0.0
    dialog = None
    closed_cleanly = False

    def _close_prompt_or_gone(snap: uidump.Snapshot) -> bool:
        nonlocal next_close, dialog, closed_cleanly
        dlg = snap.front_dialog()
        if dlg is not None:
            dialog = dlg
            return True
        # Require at least one super-w attempt (next_close > 0.0) so a
        # transient empty-title snapshot on poll 1 does not fake a clean close.
        if next_close > 0.0 and not snap.find(title_contains="Untitled-1", visible=True):
            closed_cleanly = True
            return True
        now = _s().time.monotonic()
        if now >= next_close:
            # Diagnostic interpreter windows can make Photoshop miss one input
            # poll. Re-activate the already gated document and resend the
            # idempotent close command on a bounded cadence.
            vnc.held_click(
                title.left + min(100, (title.right - title.left) // 2),
                title.top + 10,
                settle=0.25,
                hold=0.12,
            )
            vnc.key("super-w")
            next_close = now + 2.0
        return False

    try:
        driver.wait_for(
            _close_prompt_or_gone,
            step="photoshop_close_untitled_document",
            timeout=20.0,
            poll=0.25,
            snapshot_timeout=5.0,
            guards_pipeline=_s()._non_modal_guard_pipeline(),
            capture_bundle_on_failure=True,
        )
    except _s().waits.WaitTimeoutError:
        dialog = None
    if closed_cleanly:
        # A close without a prompt is valid only if Photoshop did not mark
        # the fill dirty. The disposable clone still prevents persistence.
        return _s().time.monotonic() - started
    if dialog is None:
        raise RuntimeError("Photoshop did not close or ask whether to save the changed document")
    _s()._capture_state(vnc, runner.dump_dir, artifacts, "07-discard-dialog")
    discard = _s().file_dialog.find_button(dialog, "Don't Save", "No", require_actionable=False)
    if discard is None:
        raise RuntimeError(
            "Photoshop discard dialog lacked a Don't Save/No button: "
            f"{[(item.type, item.text) for item in dialog.items]}")
    vnc.held_click(*discard.rect.center)
    driver.wait_for(
        lambda s: (
            s.front_dialog() is None
            and not s.find(title_contains="Untitled-1", visible=True)
        ),
        step="photoshop_untitled_discard_dismissed",
        timeout=15.0,
        poll=0.25,
        guards_pipeline=_s()._non_modal_guard_pipeline(),
        capture_bundle_on_failure=True,
    )
    return _s().time.monotonic() - started
