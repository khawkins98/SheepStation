#!/usr/bin/env python3
"""Clone-based AppleWorks 6.2 word-processing workload and lifecycle gate."""

from __future__ import annotations

from contextlib import ExitStack, suppress
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile
import time
import uuid

from sse2e import (
    drive,
    expected_failure,
    fast_path,
    finder as finder_mod,
    guards,
    imagecmp,
    jit_native_map,
    journey,
    observe,
    ocr,
    phase_profile,
    session,
    uidump,
    vm_policy,
    waits,
    work_count,
)
from sse2e.vnc import Vnc
from sse2e.driver import UiDriver
from sse2e.session import SlotRunner, file_sha256, treatment_from_environment

# The read-only HFS+ catalog reader lives in SheepShaver/tools; e2e is not an
# installed package, so expose that directory the way sse2e.bootvol does.
TOOLS_DIR = Path(__file__).resolve().parents[1] / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
import ns_hfs_disk_receipt as hfsplus  # noqa: E402


HERE = Path(__file__).resolve().parent
PROFILE = "newworld-e2e-v0228"
# #2851 New Classic census: NS_E2E_CENSUS_PROFILE swaps the product profile for an
# explicitly named profile (e.g. newclassic-*) so the same runner can score New Classic. Unset (the
# default, and every product/gate run) leaves PROFILE byte-identical. It does NOT make the
# runner's product-only witnesses ([VM-STATE] policy, GMAC, cutover) apply to newclassic;
# a failure on those is a contract mismatch, not a guest result.
PROFILE = os.environ.get("NS_E2E_CENSUS_PROFILE") or PROFILE
DEFAULT_DISK = Path(
    "/Users/Shared/macemu/macos922-productivity-photoshop701-appleworks62.dsk")
SEED_OCCURRENCES = 10
EXPANSION_ROUNDS = 12
EXPECTED_REPLACEMENTS = SEED_OCCURRENCES * (2 ** EXPANSION_ROUNDS)
RESULT_DIALOG_BOX = (105, 85, 535, 220)
RESULT_DIALOG_RMS_MIN = 20.0
SEED_TEXT = "NewSheep office benchmark alpha beta gamma. " * SEED_OCCURRENCES
# Human typing pace for the seed: one character every 80 ms, about 12.5 chars/s.
# WHY (#2058): the emulator's ADB keyboard ring holds 64 key edges
# (ADB_HLE_KEY_RING_SIZE) and the guest drains it only as fast as ADB autopoll
# Talk-R0 replies take keys, slower still while AppleWorks reflows the line. A
# host stream faster than that drain fills the ring and later key-downs are
# refused (`hw_key_overflow`), so the document silently loses characters. At
# the old 0.01 s the 440-character seed (about 1,240 edges with Shift) measured
# overflow=330 and Change All found 4096 instead of 40960; at 0.08 s it measured
# overflow=0 and the exact 40960. A person cannot type this fast, so the old
# pace tested the harness, not the product. Short strings (under about 30
# characters, i.e. under 64 edges) cannot overflow at any pace; only long ones
# need this. Do not lower it without re-measuring the [ADB-KEY] summary.
SEED_KEY_DELAY_S = 0.08
# Saved-document name, letters only so it round-trips through Shift-aware typing.
# The Save dialog proposes "untitled.cwk" with only "untitled" selected (observed,
# run 4 on 2026-10-22), so typing replaces the stem and the catalog name keeps
# the ".cwk" suffix.
SAVE_NAME = "NSAWSmoke"
SAVED_FILE_NAME = f"{SAVE_NAME}.cwk"
# Bytes the saved document must contain: proof the file holds the post-Change All
# text, not an empty or pre-expansion document.
SAVED_TEXT_WITNESS = b"NewSheep office benchmark omega beta gamma."
ADB_KEY_SUMMARY = re.compile(r"\[ADB-KEY\] summary (?P<fields>.*)$", re.MULTILINE)

# Expected-failure slot (shared sse2e.expected_failure banners and result.json stamp; it never
# changes the measured verdict or exit code). #2058's registration is RETIRED: its residual FAIL
# was the harness typing faster than the guest's ADB key ring drains (see SEED_KEY_DELAY_S).
# Paced, the full lifecycle (40960 replacements, Save, Quit, authentic shutdown) passes, and
# lost keys now fail the run closed. A FAIL here is a regression; re-register only with a tracker.
EXPECTED_FAILURE: dict[str, object] | None = None
EXPECTED_FAILURE_TARGET = "make e2e-newworld-appleworks (AppleWorks 6.2 workload)"


def _ocr(path: Path) -> str:
    """Read custom-control/dialog text via ``sse2e.ocr``.

    Failure raises ``ocr.OcrUnmeasured``, which ``_report_failure`` scores as
    ``INCONCLUSIVE`` (exit 4), never ``FAIL``.
    """
    return ocr.read(path)


def workload_vm_pin() -> str | None:
    """Match the treatment scheduled by SlotRunner for the v02.28 E2E profile."""
    treatment = session.treatment_from_environment()
    if treatment and treatment[0] == "NS_M18_GUEST_VM_OFF":
        return treatment[1]
    if treatment or os.environ.get(session.REQUIRE_HEARTBEAT_QUIET_ENV) == "1":
        return "1"
    return None


def qualify_workload_vm(log: str, *, pin: str | None,
                        disk_asks_for_vm: bool | None) -> dict:
    # Only an explicitly unset experiment arm requires default provenance.
    # An ordinary functional run admits either consistent policy.
    unset = pin == session.UNSET_TREATMENT_VALUE
    expect = None
    if pin and not unset:
        expect = vm_policy.GUEST_CONTROLLED if pin.startswith("0") else vm_policy.HYBRID
    failures = vm_policy.policy_failures(log, expect=expect, disk_asks_for_vm=disk_asks_for_vm)
    evidence = vm_policy.read(log)
    if unset and not evidence.by_default:
        failures.append("unset VM treatment expected a default decision")
    elif pin and not unset:
        # ns_guest_vm_decide limits the source value to 16 bytes.
        printed = os.fsencode(pin)[:16].decode("utf-8", errors="replace")
        source = f"NS_M18_GUEST_VM_OFF={printed}"
        if evidence.policy_source != source:
            failures.append(f"expected source={source}, got {evidence.policy_source}")
    if failures:
        raise RuntimeError("VM policy qualification failed: " + "; ".join(failures))
    return evidence.to_dict()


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


def _host_contention_snapshot(exclude_pids=frozenset()) -> dict[str, object]:
    return journey.host_contention_snapshot(exclude_pids)


def _start_profile(runner: SlotRunner, on_wait=None):
    return journey.start_profile(runner, on_wait=on_wait)


def _validate_provenance(runner: SlotRunner):
    return journey.validate_provenance(runner)


def _open_finder_path(
    runner: SlotRunner, vnc: Vnc, artifacts: Path, components: tuple[str, ...]
) -> None:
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
        # A plain sample may repeatedly expose only the Control Strip's
        # empty utility during restoration. Bind navigation to Process Manager.
        with uidump.foreground_snapshots():
            finder_mod.open_path(driver, components, timeout=60.0)
    except (finder_mod.FinderError, finder_mod.FinderOpenError) as exc:
        raise RuntimeError(str(exc)) from exc


def _capture(vnc: Vnc, artifacts: Path, stem: str) -> None:
    error: Exception | None = None
    for _ in range(5):
        try:
            vnc.capture(str(artifacts / f"{stem}.png"))
            return
        except Exception as exc:
            error = exc
            time.sleep(0.5)
    raise RuntimeError(f"could not capture {stem}: {error}")


def _clone_disk(source: Path, output: Path) -> None:
    try:
        session.clone_disk(source, output, allow_full_copy=False)
    except session.CloneRefused as exc:
        raise RuntimeError(f"could not clone AppleWorks disk: {exc}") from exc


def _require_ocr(path: Path, *needles: str) -> str:
    text = _ocr(path)
    folded = text.casefold()
    missing = [needle for needle in needles if needle.casefold() not in folded]
    if missing:
        raise RuntimeError(f"AppleWorks UI lacked OCR text {missing}: {text!r}")
    path.with_suffix(".ocr.txt").write_text(text)
    return text


def _replacement_count(text: str) -> int:
    match = re.search(r"([\d,]+)\s+occurrence", text, re.IGNORECASE)
    if match is None:
        raise ValueError(f"replacement result lacks an occurrence count: {text!r}")
    return int(match.group(1).replace(",", ""))


def _adb_key_summary(log: str) -> dict[str, int]:
    """Parse the emulator's last ``[ADB-KEY] summary`` line into integer fields.

    The line is printed by ``hw_key_summary()`` (shared/adb.cpp) from an atexit
    hook that exists only when ``NS_ADB_KEY_TRACE`` is armed, so this runner arms
    it. A missing line is a missing measurement, never zero lost keys.
    """
    matches = list(ADB_KEY_SUMMARY.finditer(log))
    if not matches:
        raise RuntimeError(
            "emulator log lacks an [ADB-KEY] summary line, so lost keys are UNMEASURED "
            "(is NS_ADB_KEY_TRACE armed?)")
    fields: dict[str, int] = {}
    for token in matches[-1].group("fields").split():
        name, _, value = token.partition("=")
        if value.isdigit():
            fields[name] = int(value)
    return fields


def _require_no_lost_keys(summary: dict[str, int]) -> None:
    """Fail closed when the host typed keys the guest never received (#2058).

    ``overflow`` counts key-downs refused by the full 64-slot ring. ``delivered``
    below ``attempted`` also covers edges discarded by a queue reset or still
    pending at exit. Either means the document may not hold what was typed, so a
    later count or OCR result cannot be trusted. Fields absent from an older
    printer are not compared.
    """
    overflow = summary.get("overflow")
    if overflow is None:
        raise RuntimeError(f"[ADB-KEY] summary lacks overflow=: {summary!r}")
    if overflow > 0:
        raise RuntimeError(
            f"guest ADB key ring overflowed: {overflow} key edge(s) dropped "
            f"(attempted={summary.get('attempted')} delivered={summary.get('delivered')}); "
            "the host typed faster than the guest drains keys")
    attempted, delivered = summary.get("attempted"), summary.get("delivered")
    if attempted is not None and delivered is not None and delivered != attempted:
        raise RuntimeError(
            f"guest received fewer keys than the host typed: delivered={delivered} "
            f"attempted={attempted}")


def _record_failure_key_summary(artifacts: Path, result: dict[str, object],
                                log_name: str) -> None:
    """On a FAIL, attach the key summary so lost input is named next to the error."""
    if result.get("verdict") != "FAIL" or "adb_key_summary" in result:
        return
    log = artifacts / log_name
    if not log.is_file():
        return
    try:
        summary = _adb_key_summary(log.read_text(errors="replace"))
    except RuntimeError:
        return
    result["adb_key_summary"] = summary
    _write_result(artifacts, result)
    if summary.get("overflow", 0) > 0:
        print(f"NOTE: [ADB-KEY] overflow={summary['overflow']} -- typed input was lost "
              "in this run, which can explain a wrong count or OCR result.")


def _read_saved_document(image: Path, name: str,
                         folder: str = "/Desktop Folder") -> tuple[str, int, bytes, list[str]]:
    """Read one uniquely named file's data fork from a stopped HFS+ disk image.

    WHY this reader: the productivity disk is HFS+ inside an HFS wrapper, and
    sse2e.persistence (sheeplib.hfs) reads only classic HFS, i.e. the wrapper,
    where Mac OS 9 never saves documents (it reported 0 matches for a file the
    guest Desktop showed, run 5 on 2026-10-22). ns_hfs_disk_receipt opens the
    image read-only, never mounts it, and refuses ambiguity or a fork that
    needs extents-overflow records instead of guessing.

    The file must be exactly ``folder/name`` (the Save dialog's observed
    destination is Desktop). Other same-name files are returned, not rejected:
    one Save also creates recent-item aliases of the same name (observed, run 9
    on 2026-10-22: "/System Folder/Apple Menu Items/Recent Documents/" and
    "/Documents/AppleWorks User Data/Starting Points/Recent Items/").
    Returns (path, cnid, data, every same-name path).
    """
    reader = hfsplus.Reader(image)
    try:
        _part, volume, _rejected = hfsplus.select_volume(reader, hfsplus.parse_apm(reader))
        same_name = [item for item in volume.catalog_inventory()
                     if item["type"] == "file" and item["name"] == name]
        paths = sorted(item["path"] for item in same_name)
        wanted = f"{folder}/{name}"
        matches = [item for item in same_name if item["path"] == wanted]
        if len(matches) != 1:
            raise RuntimeError(
                f"expected exactly one HFS+ file {wanted!r} on the clone, found "
                f"{len(matches)} (same-name files: {paths})")
        item = matches[0]
        fork = item["dataFork"]
        if fork["extentCoverage"] != "full":
            raise RuntimeError(
                f"saved document {item['path']} needs extents-overflow records; "
                "its content is UNMEASURED by this reader")
        data = volume.read_fork(
            hfsplus.Fork(fork["size"], fork["totalBlocks"],
                         [hfsplus.Extent(start, count) for start, count in fork["extents"]]),
            "saved document data fork")
        return item["path"], item["cnid"], data, paths
    finally:
        reader.close()


def _latest_appleworks_modal(runner: SlotRunner):
    events = [event for event in (
        observe.parse_app(line) for line in runner.log_text().splitlines()
    ) if event is not None]
    return next((event for event in reversed(events)
                 if event.modal and "appleworks" in event.app.casefold()), None)


def _await_replacement_result(vnc: Vnc, warning_path: Path, result_path: Path,
                              timeout: float = 60.0) -> tuple[float, str]:
    """Observe the cheap visual boundary, then independently OCR-prove it."""
    started = time.monotonic()
    deadline = started + timeout
    last_text = ""
    while time.monotonic() < deadline:
        vnc.capture(str(result_path))
        visible_at = time.monotonic()
        if imagecmp.region_rms(warning_path, result_path, RESULT_DIALOG_BOX) \
                >= RESULT_DIALOG_RMS_MIN:
            last_text = _ocr(result_path)
            folded = last_text.casefold()
            if "occurrence" in folded and "replaced" in folded:
                result_path.with_suffix(".ocr.txt").write_text(last_text)
                return visible_at - started, last_text
        time.sleep(0.1)
    raise RuntimeError(f"AppleWorks replacement result did not appear: {last_text!r}")


RESTORED_WINDOW = "AppleWorks 6"


def _restoration_seen(log: str) -> bool:
    """True once Finder has brought its saved AppleWorks 6 window front after READY."""
    ready = log.rfind("[READY]")
    if ready < 0:
        return False
    return any(event is not None and event.app == "Finder" and event.title == RESTORED_WINDOW
               for event in map(observe.parse_app, log[ready:].splitlines()))


def _await_window_restoration(runner: SlotRunner, timeout: float = 60.0) -> float | None:
    """Wait, without input, for Finder to restore this medium's saved windows.

    The productivity disk saves "Applications (Mac OS 9)" and "AppleWorks 6"
    open. Finder restores them 5-12 s after READY (seven runs, 2026-10-22). Type-
    to-select sent before that lands in the restored window instead of the
    Desktop: runs 1 and 6 typed "untitled" into AppleWorks 6 and opened
    Starting Points. Returns seconds waited, or None when no restoration was
    seen within the bound; the navigation helper still checks every step, so
    a miss is recorded, not scored.
    """
    started = time.monotonic()
    deadline = started + timeout
    while time.monotonic() < deadline:
        runner.verify(require_live=True)
        if _restoration_seen(runner.log_text()):
            return time.monotonic() - started
        time.sleep(0.5)
    return None


def _await_finder_answers(runner: SlotRunner, timeout: float = 90.0) -> float:
    """Wait until Finder services one UIDUMP request, without sending input.

    READY can precede Finder's first idle on this medium: one run on
    2026-10-22 (run 3) showed an icon-less desktop with a watch cursor and the
    navigation helper's single 10 s query timed out. Waiting here adds no input
    and does not certify the Desktop: the navigation helper still requires it.
    """
    started = time.monotonic()
    try:
        # Any completed snapshot answers this readiness question. The shared wait
        # keeps a guest-read refusal visible even if subsequent requests go silent.
        waits.wait_for_snapshot(
            lambda *, timeout: uidump.snapshot(runner.dump_dir, timeout=timeout),
            lambda snap: True,
            step="appleworks_finder_answer", timeout=timeout, lease=runner,
            capture_bundle_on_failure=False, clock=time.monotonic, sleep=time.sleep,
        )
    except waits.WaitTimeoutError as exc:
        raise RuntimeError(
            f"Finder did not answer a UI snapshot within {timeout:.0f}s of READY: {exc}") from exc
    return time.monotonic() - started


def _save_panel_labels(path: Path) -> bool:
    # On this fixed 640x480 profile, document text can dominate page OCR.
    # Require the Save title, both format choices and the Save button on
    # the same capture. A missing label must never authorize filename input.
    for box, expected in (
        ((302, 71, 338, 89), "save"),
        ((325, 359, 465, 376), "document template"),
        ((440, 395, 519, 414), "save"),
    ):
        result = ocr.read_region(path, box, psm=7)
        if " ".join(result.text.casefold().split()) != expected:
            return False
    return True


def _await_save_dialog(vnc: Vnc, path: Path, timeout: float = 20.0) -> str:
    """Wait for the Save dialog, OCR-proved by its title/button and format radio.

    "Save" and "Template" (the File Format radio label) appear in neither the
    document text nor the menu bar, so a match comes from the dialog. Missing it
    is a FAIL, never a reason to type the name blind. "Name:" is not used: OCR
    mangled it on the observed frame.
    """
    deadline = time.monotonic() + timeout
    text = ""
    while time.monotonic() < deadline:
        vnc.capture(str(path))
        text = _ocr(path)
        folded = text.casefold()
        if time.monotonic() >= deadline:
            break
        if ("save" in folded and "template" in folded) or _save_panel_labels(path):
            # A late OCR result no longer authorizes typing in this dialog.
            if time.monotonic() >= deadline:
                break
            path.with_suffix(".ocr.txt").write_text(text)
            return text
        time.sleep(min(0.5, max(0, deadline - time.monotonic())))
    raise RuntimeError(f"AppleWorks Save dialog did not appear: {text!r}")


FINDER_SETTLE_QUIET_S = 5.0


def _finder_settled(events, quiet_since: float | None, now: float) -> bool:
    """Decide from the [APP] events after Quit whether Finder has taken over.

    Rule 1 (original): the last four events are free of AppleWorks and include
    Finder. Rule 2: the newest event is a non-modal Finder event and no event has
    followed it for FINDER_SETTLE_QUIET_S. Rule 2 exists because [APP] prints
    only on a change: once Finder stays front, rule 1 waits on background-app
    noise (Control Strip, Folder Actions) that may never come. Run 8
    (2026-10-22, load 11) showed Finder front on screen with three events after
    Quit and timed out. Rule 2 is never enough alone; the caller confirms it
    with a fresh UIDUMP reply.
    """
    recent = events[-4:]
    if (len(recent) == 4
            and not any("appleworks" in event.app.casefold() for event in recent)
            and any(event.app == "Finder" for event in recent)):
        return True
    return bool(events and events[-1].app == "Finder" and not events[-1].modal
                and quiet_since is not None and now - quiet_since >= FINDER_SETTLE_QUIET_S)


def _finder_menus_answer(runner: SlotRunner) -> bool:
    """A fresh UIDUMP reply whose menu bar is Finder's (only Finder has Special)."""
    try:
        snap = uidump.snapshot(runner.dump_dir, timeout=5.0)
    except TimeoutError:
        return False
    menus = {menu.title for menu in snap.menu_bar.menus} if snap.menu_bar else set()
    return "Special" in menus and not snap.modal_active


def _await_finder(runner: SlotRunner, since: int, timeout: float = 30.0) -> float:
    started = time.monotonic()
    deadline = started + timeout
    last_count, quiet_since = -1, None
    while time.monotonic() < deadline:
        events = [event for event in (
            observe.parse_app(line) for line in runner.log_text().splitlines()[since:]
        ) if event is not None]
        now = time.monotonic()
        if len(events) != last_count:
            last_count, quiet_since = len(events), now
        if _finder_settled(events, quiet_since, now):
            recent = events[-4:]
            rule1 = len(recent) == 4 and not any(
                "appleworks" in event.app.casefold() for event in recent)
            if rule1 or _finder_menus_answer(runner):
                return time.monotonic() - started
            quiet_since = time.monotonic()  # retry rule 2 after another quiet window
        if not runner.is_running():
            raise RuntimeError("emulator exited while quitting AppleWorks")
        time.sleep(0.2)
    raise RuntimeError("AppleWorks did not settle away to Finder after Quit")


def main(*, shared_slot: bool = False) -> int:
    """Run the workload between expected-failure banners (#2058).

    The banners and the result.json stamp are additive; the return value is exactly the
    measured exit code of ``_run_smoke``.
    """
    expected = EXPECTED_FAILURE
    run: dict[str, object] = {}
    if expected is not None:
        print(expected_failure.banner(expected, target=EXPECTED_FAILURE_TARGET, when="start"),
              flush=True)
    code: int | None = None
    try:
        code = _run_smoke(run, shared_slot=shared_slot)
        return code
    finally:
        if expected is not None:
            artifacts = run.get("artifacts")
            verdict = (expected_failure.stamp_result(artifacts / "result.json", expected)
                       if isinstance(artifacts, Path) else None)
            print(expected_failure.banner(expected, target=EXPECTED_FAILURE_TARGET,
                                          when="end", verdict=verdict, code=code), flush=True)


def _await_region_transition(
    driver: UiDriver,
    baseline: Path,
    box: tuple[int, int, int, int],
    *,
    rms_min: float = 8.0,
    step: str = "region_transition",
    timeout: float = 10.0,
    settle_timeout: float = 6.0,
    guards_pipeline: guards.GuardPipeline | None = None,
) -> None:
    """Wait until ``box`` visually diverges from ``baseline``, then settles."""
    with tempfile.TemporaryDirectory(prefix="aw-transition-") as tmp:
        probe = Path(tmp) / "probe.png"

        def _changed() -> bool:
            driver.capture_screen(probe)
            return imagecmp.region_rms(baseline, probe, box) >= rms_min

        waits.wait_until(
            _changed,
            step=step,
            timeout=timeout,
            poll=0.25,
            guards_pipeline=guards_pipeline,
            session=driver.session,
            artifacts_dir=driver.artifacts_dir,
            capture_bundle_on_failure=False,
            clock=time.monotonic,
            sleep=time.sleep,
        )
    driver.wait_for_region_settle(
        box,
        consecutive=2,
        poll=0.25,
        step=f"{step}_settle",
        timeout=settle_timeout,
        enforce_guards=False,
    )


def _quit_appleworks_to_finder(
    driver: UiDriver,
    runner: SlotRunner,
    vnc: Vnc,
    artifacts: Path,
    *,
    guards_pipeline: guards.GuardPipeline,
) -> float:
    quit_started = time.monotonic()
    quit_since = len(runner.log_text().splitlines())
    try:
        # Pass app_name=None because Finder keeps the "AppleWorks 6" folder window open;
        # confirm [APP] left AppleWorks below.
        with uidump.foreground_snapshots():
            finder_mod.quit_to_finder(
                driver,
                session=runner,
                vnc=vnc,
                app_name=None,
                avoid_titles=("Button Bar", SAVED_FILE_NAME),
                save_policy="fail",
                settle_frames=3,
                timeout=30.0,
                reissue_after=5.0,
                max_reissues=2,
                guards_pipeline=guards_pipeline,
                qualified=True,
            )
        quit_lines = runner.log_text().splitlines()[quit_since:]
        tail_events = [
            ev
            for ln in quit_lines
            if (ev := observe.parse_app(ln)) is not None
        ]
        if tail_events and "appleworks" in tail_events[-1].app.casefold():
            waits.wait_for_app_event(
                runner.log_text,
                lambda ev: ev.app == "Finder" and not ev.modal,
                cursor=quit_since + len(quit_lines),
                step="appleworks_quit_app_event",
                timeout=10.0,
                guards_pipeline=guards_pipeline,
                session=runner,
                artifacts_dir=artifacts,
                clock=time.monotonic,
                sleep=time.sleep,
            )
        return time.monotonic() - quit_started
    except (
        finder_mod.FinderQuitError,
        guards.GuardTrippedError,
        waits.WaitTimeoutError,
        RuntimeError,
    ) as exc:
        # Keep the screen that held AppleWorks: a "save changes" alert here
        # means the Save above did not take.
        with suppress(Exception):
            _capture(vnc, artifacts, "99-quit-refused")
        raise RuntimeError("AppleWorks did not settle away to Finder after Quit") from exc


def _run_smoke(run: dict[str, object], *, shared_slot: bool) -> int:
    source = Path(os.environ.get(
        "NS_E2E_APPLEWORKS_DISK", str(DEFAULT_DISK))).resolve()
    if not source.is_file():
        print(f"FAIL: AppleWorks source disk is absent: {source}")
        return 1
    sample_seconds = int(os.environ.get(
        "NS_E2E_APPLEWORKS_HOST_SAMPLE_SECONDS", "0"))
    native_map_enabled = os.environ.get("NS_E2E_JIT_NATIVE_MAP") == "1"
    if native_map_enabled and not sample_seconds:
        print("FAIL: NS_E2E_JIT_NATIVE_MAP requires an AppleWorks host sample")
        return 1
    requested_artifacts = os.environ.get("NS_E2E_APPLEWORKS_ARTIFACT_DIR", "")
    artifacts = (Path(requested_artifacts).resolve() if requested_artifacts else
                 HERE / "artifacts" /
                 (time.strftime("newworld-appleworks62-%Y%m%d-%H%M%S-") + uuid.uuid4().hex))
    if artifacts.exists():
        print(f"FAIL: AppleWorks artifact directory already exists: {artifacts}")
        return 1
    artifacts.mkdir(parents=True)
    run["artifacts"] = artifacts
    dump_dir = artifacts / "ui"
    dump_dir.mkdir()
    work = Path(tempfile.mkdtemp(prefix="ns-appleworks62-"))
    media = work / "system.dsk"
    scored_log_files = ExitStack()
    runner: SlotRunner | None = None
    vnc: Vnc | None = None
    profile_client = None
    profile_active = False
    profile_enabled = os.environ.get("NS_E2E_APPLEWORKS_PROFILE") == "1"
    host_sample: phase_profile.HostSample | None = None
    native_map_path = artifacts / "jit-native-map.tsv"
    if profile_enabled:
        os.environ["NS_E2E_PHASE_PROFILE"] = "1"
    treatment = treatment_from_environment()
    result: dict[str, object] = {
        "schema_version": 1,
        "source_disk": str(source),
        "source_sha256": file_sha256(source),
        "treatment": ({"name": treatment[0], "value": treatment[1]}
                      if treatment else None),
        "workload": {
            "application": "AppleWorks 6.2",
            "operation": "word-processing Change All",
            "seed_occurrences": SEED_OCCURRENCES,
            "expansion_rounds": EXPANSION_ROUNDS,
            "expected_replacements": EXPECTED_REPLACEMENTS,
        },
        "host_repair_dismissed": False,
    }
    try:
        _clone_disk(source, media)
        # #2058: the productivity System defaults to VM ON (no saved record),
        # and needs #1882's data+fetch
        # split (value "1") before #1897's hybrid can decline VM authentically.
        # Otherwise StartVM falls back to forced-zero and disables extensions,
        # which previously coincided with AppleWorks' -2817 refusal. Do not dismiss that
        # alert: it would hide a failed startup. Keep this opt-in local because
        # the shared profile also serves Photoshop, installers and ROM baselines.
        # NS_ADB_KEY_TRACE arms the exit-time [ADB-KEY] summary that the lost-key
        # check below reads. Its per-edge output is capped at 64+64+64 lines, so
        # it costs a few hundred stderr lines, not per-key work for the whole run.
        # NS_UI_FOREGROUND_SNAPSHOT=1 arms the guest foreground-v1 provider for
        # Finder navigation and quit. Editor snapshots stay plain (#3753).
        extra_env: dict[str, str] = {
            "NS_ADB_KEY_TRACE": "1",
            "NS_UI_FOREGROUND_SNAPSHOT": "1",
        }
        if native_map_enabled:
            extra_env.update({"NS_JIT_NATIVE_MAP": str(native_map_path)})
        work_ab = os.environ.get("NS_E2E_WORK_AB") == "1"
        if work_ab:
            extra_env["NS_READY_CPU"] = "1"
        shared_admission = shared_slot or work_ab
        slot_override = os.environ.get("NS_E2E_SLOT")
        slot = int(slot_override) if slot_override is not None else (None if shared_admission else 3)
        runner = SlotRunner(media, dump_dir, slot, profile=PROFILE, extra_env=extra_env,
                            emulator_args=("--mousebus", "adb", "--noclipboard", "true"),
                            slot_exclusive=not shared_admission, functional_admission=shared_admission)
        if shared_admission:
            result["boot_admission"] = runner.boot_admission
        if work_ab:
            result["work_ab"] = True
        runner.scored_log_files = scored_log_files
        runner.start()
        binary, metadata, launch = _validate_provenance(runner)
        result["launch_provenance"] = {
            "binary": str(binary),
            "experiment": metadata,
            "launch": launch,
        }
        vnc = runner.attach_console(guarded=shared_slot)
        if not drive._await_ready(runner, 240.0, vnc=vnc, artifacts=artifacts, stats=result):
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

        driver = UiDriver(
            session=runner,
            vnc=vnc,
            snapshot_transport=session.FilePollSnapshotTransport(dump_dir),
            dump_dir=dump_dir,
            artifacts_dir=artifacts,
            clock=time.monotonic,
            sleep=time.sleep,
        )
        non_modal_guards = guards.GuardPipeline(
            [guards.DSErrGuard(), guards.DiskRepairGuard(), guards.SoftwareUpdateGuard()]
        )

        _open_finder_path(
            runner, vnc, artifacts,
            ("untitled", "Applications (Mac OS 9)"))
        # This disk sometimes publishes degenerate folder geometry. Allow the
        # APP event to be missed, but require a usable folder before typing again.
        with uidump.foreground_snapshots():
            folder_cursor = finder_mod.dispatch_open(
                driver, "AppleWorks 6", parent_title="Applications (Mac OS 9)", timeout=30.0,
                select_settle=uidump.FINDER_SELECT_SETTLE,
                cursor=lambda: len(runner.log_text().splitlines()),
            )
        with suppress(waits.WaitTimeoutError):
            waits.wait_for_app_event(
                runner.log_text,
                lambda event: event.app == "Finder" and event.title == "AppleWorks 6",
                cursor=folder_cursor,
                step="appleworks_folder_open",
                timeout=10.0,
                guards_pipeline=non_modal_guards,
                session=runner,
                artifacts_dir=artifacts,
                capture_bundle_on_failure=False,
                clock=time.monotonic,
                sleep=time.sleep,
            )
        driver.wait_for_region_settle(
            (10, 40, 630, 440),
            consecutive=2,
            poll=0.25,
            step="appleworks_folder_settle",
            timeout=5.0,
            enforce_guards=False,
        )
        _capture(vnc, artifacts, "00-appleworks-folder")
        with uidump.foreground_snapshots():
            since = finder_mod.dispatch_open(
                # Folder Actions can temporarily publish only its zero-area
                # window. Budget for a fresh parent without retyping the name.
                driver, "AppleWorks 6.app", parent_title="AppleWorks 6", timeout=30.0,
                select_settle=uidump.FINDER_SELECT_SETTLE,
                cursor=lambda: len(runner.log_text().splitlines()),
            )
        try:
            waits.wait_for_app_event(
                runner.log_text,
                lambda event: "appleworks" in event.app.casefold(),
                cursor=since,
                step="appleworks_launch",
                timeout=60.0,
                guards_pipeline=non_modal_guards,
                session=runner,
                artifacts_dir=artifacts,
                capture_bundle_on_failure=True,
                clock=time.monotonic,
                sleep=time.sleep,
            )
        except (waits.WaitTimeoutError, guards.GuardTrippedError) as exc:
            # Keep the screen that refused the launch: a Finder-owned modal
            # (for example a missing shared library) is otherwise invisible.
            with suppress(Exception):
                _capture(vnc, artifacts, "99-launch-failed")
            raise RuntimeError("AppleWorks did not launch") from exc
        _await_region_transition(
            driver,
            artifacts / "00-appleworks-folder.png",
            (30, 140, 260, 280),
            rms_min=8.0,
            step="appleworks_starting_points_open",
            timeout=15.0,
            settle_timeout=10.0,
            guards_pipeline=non_modal_guards,
        )
        _capture(vnc, artifacts, "01-starting-points")

        # Starting Points is a custom AppleWorks window that UIDUMP cannot
        # enumerate. In the fixed 640x480 benchmark profile, Word Processing is
        # the first large icon in the panel's Basic tab.
        vnc.held_click(60, 190)
        _await_region_transition(
            driver,
            artifacts / "01-starting-points.png",
            (20, 80, 620, 420),
            rms_min=10.0,
            # Slow native captures can exhaust six seconds in three
            # frames. Still require the same two stable comparisons.
            step="appleworks_word_processing_open",
            settle_timeout=15.0,
            timeout=15.0,
            guards_pipeline=non_modal_guards,
        )
        _capture(vnc, artifacts, "02-word-processing")
        vnc.type_text(SEED_TEXT, delay=SEED_KEY_DELAY_S)
        driver.wait_for_region_settle(
            (20, 60, 620, 300),
            consecutive=2,
            poll=0.3,
            step="appleworks_seed_reflow_settle",
            timeout=8.0,
            enforce_guards=False,
        )
        # Expand through the guest clipboard rather than flooding ADB with a
        # large host text stream. Host clipboard sharing remains disabled.
        for _ in range(EXPANSION_ROUNDS):
            vnc.key("super-a")
            vnc.key("super-c")
            vnc.key("right")
            vnc.key("super-v")
            # PACE: allow clipboard paste reflow per doubling round.
            time.sleep(0.5)
        driver.wait_for_region_settle(
            (20, 60, 620, 420),
            consecutive=2,
            poll=0.5,
            step="appleworks_expansion_settle",
            timeout=10.0,
            enforce_guards=False,
        )
        _capture(vnc, artifacts, "03-seeded-document")

        # Capture the real AppleWorks Find/Change surface before selecting a
        # scored action. Discovery output is intentionally not a timing claim.
        vnc.key("super-f")
        _await_region_transition(
            driver,
            artifacts / "03-seeded-document.png",
            (40, 240, 600, 440),
            rms_min=8.0,
            step="appleworks_find_change_open",
            timeout=10.0,
            guards_pipeline=non_modal_guards,
        )
        _capture(vnc, artifacts, "04-find-change")
        # The default Find/Change position puts its button row underneath the
        # Mac OS Control Strip. Move the observed title bar upward before
        # addressing any controls; this remains inside the fixed 640x480
        # benchmark profile and avoids pretending the covered button worked.
        vnc.held_drag(320, 354, 320, 260)
        _await_region_transition(
            driver,
            artifacts / "04-find-change.png",
            (40, 200, 600, 420),
            rms_min=8.0,
            step="appleworks_find_change_moved",
            timeout=8.0,
            guards_pipeline=non_modal_guards,
        )
        _capture(vnc, artifacts, "04-find-change-moved")
        vnc.held_click(190, 304)
        vnc.type_text("alpha", delay=0.08)
        vnc.held_click(420, 304)
        vnc.type_text("omega", delay=0.08)
        _capture(vnc, artifacts, "05-find-change-ready")
        warning_cursor = len(runner.log_text().splitlines())
        vnc.held_click(160, 364)
        waits.wait_for_app_event(
            runner.log_text,
            lambda event: event.modal and "appleworks" in event.app.casefold(),
            cursor=warning_cursor,
            step="appleworks_change_all_warning_modal",
            timeout=15.0,
            guards_pipeline=non_modal_guards,
            session=runner,
            artifacts_dir=artifacts,
            capture_bundle_on_failure=True,
            clock=time.monotonic,
            sleep=time.sleep,
        )
        warning_path = artifacts / "06-change-all-warning.png"

        def _warning_ocr_ready() -> str | None:
            _capture(vnc, artifacts, "06-change-all-warning")
            text = _ocr(warning_path)
            folded = text.casefold()
            if "change all" in folded and "not undoable" in folded:
                warning_path.with_suffix(".ocr.txt").write_text(text)
                return text
            return None

        try:
            waits.wait_until(
                _warning_ocr_ready,
                step="appleworks_change_all_warning_ocr",
                timeout=10.0,
                poll=0.25,
                guards_pipeline=non_modal_guards,
                session=runner,
                artifacts_dir=artifacts,
                capture_bundle_on_failure=False,
                clock=time.monotonic,
                sleep=time.sleep,
            )
        except waits.WaitTimeoutError as exc:
            _capture(vnc, artifacts, "06-change-all-warning")
            _require_ocr(warning_path, "change all", "not undoable")
            raise RuntimeError("AppleWorks Change All warning OCR did not confirm") from exc
        # Let the authentic ADB pointer fully converge on the observed OK
        # control before starting the score. AppleWorks and Control Strip can
        # alternate as the instrumented front process, so Return is not a
        # reliable owner-addressed confirmation here. The stop boundary is the
        # first cheap framebuffer transition in the result-dialog region; OCR
        # independently proves its semantic result.
        warning_event = _latest_appleworks_modal(runner)
        if warning_event is None or not warning_event.win:
            raise RuntimeError("AppleWorks warning lacked a real modal-window event")
        if profile_enabled:
            profile_client, start_stats = _start_profile(runner)
            profile_active = True
            result["phase_profile"] = {
                "semantic_boundary": "change-all-result-visible",
                "start_generation": start_stats.get("cache_generation", ""),
            }
        pid = runner._emulator_pid()
        result["host_contention"] = {
            "activity_start": _host_contention_snapshot({pid}),
        }
        if sample_seconds:
            process_command = phase_profile.validate_emulator_pid(pid, binary)
            host_sample = phase_profile.HostSample.start(
                pid, sample_seconds, artifacts / "host-change-all-sample.txt")
            result["host_sample"] = {
                "pid": pid,
                "process_command": process_command,
                "command": host_sample.command,
                "started_monotonic": host_sample.started_monotonic,
                "semantic_boundary": "change-all-result-visible",
            }
        vnc.held_click(481, 122)
        result_path = artifacts / "07-change-all-result.png"
        activity_s, replacement_text = _await_replacement_result(
            vnc, warning_path, result_path)
        if host_sample is not None:
            host_sample.request_boundary_stop()
        if profile_active and profile_client is not None:
            stop_stats = phase_profile.request_and_wait(
                profile_client, phase_profile.PROFILE_STOP, "frozen")
            profile_active = False
            frozen = json.loads(phase_profile.read_frozen_profile(profile_client))
            (artifacts / "jit-change-all-phase-profile.json").write_text(
                json.dumps(frozen, indent=2, sort_keys=True) + "\n")
            result["phase_profile"].update({
                "stop_generation": stop_stats.get("cache_generation", ""),
                "generation_stable": frozen.get("generationStable", False),
                "elapsed_s": frozen.get("elapsedSeconds", 0.0),
                "unique_blocks": frozen.get("uniqueBlocks", 0),
                "total_entries": frozen.get("total", 0),
            })
        if host_sample is not None:
            host_sample.finish_boundary_stop()
            result["host_sample"]["ended_monotonic"] = host_sample.ended_monotonic
            host_sample = None
        result_event = _latest_appleworks_modal(runner)
        if (result_event is not None and result_event.win
                and result_event.win != warning_event.win):
            result["change_all_guest_ticks"] = (
                result_event.ticks - warning_event.ticks) & 0xFFFFFFFF
            result["change_all_guest_s"] = result["change_all_guest_ticks"] / 60.0
        replacement_count = _replacement_count(replacement_text)
        result["host_contention"]["activity_end"] = _host_contention_snapshot({pid})
        result["timing_observer_free"] = bool(
            not shared_slot and not profile_enabled and not sample_seconds
            and result.get("launch_provenance", {}).get("experiment", {}).get(
                "heartbeat_quiet") is True)
        result["timing_qualified"] = result["timing_observer_free"] and all(
            snapshot.get("qualified") is True
            for snapshot in result["host_contention"].values())
        if replacement_count != EXPECTED_REPLACEMENTS:
            raise RuntimeError(
                "AppleWorks replacement count was not the expected "
                f"{EXPECTED_REPLACEMENTS}: {replacement_text!r}")
        result["replacement_count"] = replacement_count
        result["change_all_s"] = activity_s
        vnc.held_click(476, 190)
        _await_region_transition(
            driver,
            result_path,
            RESULT_DIALOG_BOX,
            rms_min=8.0,
            step="appleworks_result_dismiss",
            timeout=8.0,
            guards_pipeline=non_modal_guards,
        )
        vnc.key("esc")
        # PACE: let Esc settle before closing the modeless Find/Change window.
        time.sleep(0.5)

        # Save the expanded document as a real user would: Cmd-S on the untitled
        # document opens the Save dialog with its name field focused and the
        # default name selected, so typing replaces it and Return saves. The
        # scored witnesses come later and are independent of OCR: Quit must reach
        # Finder with no "save changes" alert (an unsaved document would raise
        # one), and after authentic shutdown the clone's HFS catalog must hold
        # exactly one file of this name carrying the replaced text.
        #
        # Esc does not close the modeless Find/Change window, and while its
        # Change field holds focus Cmd-S opened no Save dialog (measured: run 2,
        # 2026-10-22). Close it by its observed fixed-profile close box first.
        _capture(vnc, artifacts, "07b-pre-close")
        vnc.held_click(88, 263)
        _await_region_transition(
            driver,
            artifacts / "07b-pre-close.png",
            (40, 200, 600, 420),
            rms_min=8.0,
            step="appleworks_find_change_close",
            timeout=8.0,
            guards_pipeline=non_modal_guards,
        )
        _capture(vnc, artifacts, "08-find-change-closed")
        vnc.key("super-s")
        _await_save_dialog(vnc, artifacts / "08-save-dialog.png")
        vnc.type_text(SAVE_NAME, delay=SEED_KEY_DELAY_S)
        # PACE: allow ADB filename typing into the Save dialog to finish rendering.
        time.sleep(0.5)
        _capture(vnc, artifacts, "08-save-dialog-named")
        vnc.key("return")
        # About 1.8 MB of text: wait for Save dialog dismissal and write settle before quitting.
        _await_region_transition(
            driver,
            artifacts / "08-save-dialog-named.png",
            (105, 85, 535, 360),
            rms_min=8.0,
            step="appleworks_save_write_settle",
            timeout=25.0,
            settle_timeout=10.0,
            guards_pipeline=non_modal_guards,
        )
        saved_path = artifacts / "09-saved-document.png"
        _capture(vnc, artifacts, "09-saved-document")
        # Diagnostic only: the title bar is small text on a striped background,
        # so its OCR is recorded, not scored.
        saved_path.with_suffix(".ocr.txt").write_text(_ocr(saved_path))

        result["quit_s"] = _quit_appleworks_to_finder(
            driver,
            runner,
            vnc,
            artifacts,
            guards_pipeline=non_modal_guards,
        )
        _capture(vnc, artifacts, "10-finder-after-quit")
        vnc.close()
        vnc = None
        runner.request_shutdown()
        code = runner.wait(90.0)
        log = runner.read_scored_boot_log() if code == 0 else runner.log_text()
        result["full_cache_flushes"] = log.count(
            "PPC-JIT-A64: block metadata pool full, flushing before compile")
        if code != 0 or not drive.clean_shutdown(code, log):
            raise RuntimeError(f"AppleWorks lifecycle did not shut down cleanly (exit={code})")
        if runner.run_dir is not None:
            (artifacts / "emulator.log").write_text(log)
        result["clean_shutdown"] = True
        # The summary prints at process exit, so it is complete only now.
        key_summary = _adb_key_summary(log)
        result["adb_key_summary"] = key_summary
        _require_no_lost_keys(key_summary)
        # Read the saved document from the clone the guest just shut down cleanly,
        # without mounting it. This proves the Save reached the disk, not just
        # that a dialog closed.
        saved_at, saved_cnid, saved_data, same_name = _read_saved_document(
            media, SAVED_FILE_NAME)
        result["saved_document"] = {
            "name": SAVED_FILE_NAME,
            "path": saved_at,
            "same_name_paths": same_name,
            "cnid": saved_cnid,
            "data_bytes": len(saved_data),
            "text_witness_count": saved_data.count(SAVED_TEXT_WITNESS),
        }
        if SAVED_TEXT_WITNESS not in saved_data:
            raise RuntimeError(
                f"saved document {saved_at} ({len(saved_data)} bytes) lacks the expanded text")
        if native_map_enabled:
            attribution = jit_native_map.write_attribution(
                artifacts / "host-change-all-sample.txt", native_map_path,
                artifacts / "jit-change-all-native-attribution.json")
            if attribution["map_generation"] != result["full_cache_flushes"]:
                raise RuntimeError(
                    "JIT native map generation does not match the sampled generation")
            result["host_sample"]["jit_native_attribution"] = attribution
        _record_pass(runner, result)
        if PROFILE == "newworld-e2e-v0228":
            result["vm"] = qualify_workload_vm(
                log, pin=workload_vm_pin(),
                disk_asks_for_vm=True if source == DEFAULT_DISK.resolve() else None)
        result["verified"] = True
        result["bootLogReceipts"] = fast_path.receipts(
            log, runner="appleworks-smoke", best_effort_warning=True)
        if work_ab or "[READY-WORK]" in log:
            result["work_counts"] = work_count.collect_boot_work_metrics(log)
        with runner.scored_publication(artifacts, result) as stage:
            _write_result(stage, result)
        timing_label = "qualified" if result["timing_qualified"] else "non-qualifying"
        print(f"PASS: AppleWorks replaced {EXPECTED_REPLACEMENTS} occurrences in "
              f"{activity_s:.3f}s ({timing_label}), saved {SAVED_FILE_NAME} "
              f"({len(saved_data)} bytes), quit and shut down cleanly; "
              f"ADB keys attempted={key_summary.get('attempted')} "
              f"delivered={key_summary.get('delivered')} "
              f"overflow={key_summary.get('overflow')}; artifacts: {artifacts}")
        return 0
    except Exception as exc:
        # #1880: verdict FAIL or, on a lease refusal, INCONCLUSIVE (exit 4),
        # plus the slot EXIT=/TIMED_OUT= once the relay has exited.
        return _report_failure(runner, artifacts, result, exc,
                               label="AppleWorks workload", log_name="emulator.log")
    finally:
        if host_sample is not None:
            host_sample.terminate()
        if profile_active and profile_client is not None:
            try:
                phase_profile.request_and_wait(
                    profile_client, phase_profile.PROFILE_STOP, "frozen")
            except Exception:
                pass
        if profile_client is not None:
            profile_client.close()
        if vnc is not None:
            vnc.close()
        if runner is not None:
            if shared_slot:
                runner.stop_for_cleanup(work, result)
            else:
                runner.terminate()
            receipts = (fast_path.journey_receipts(runner, runner="appleworks-smoke")
                        if "bootLogReceipts" not in result else None)
            _refresh_failure(runner, artifacts, result, log_name="emulator.log")
            _record_failure_key_summary(artifacts, result, "emulator.log")
            if any(key in result for key in ("unbound_relay_cleanup", "cleanup_error",
                                             "cleanup_pending")):
                _write_result(artifacts, result)
            fast_path.publish_journey_receipts(artifacts, result, receipts)
        if "cleanup_pending" not in result:
            shutil.rmtree(work, ignore_errors=True)
        scored_log_files.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--shared-slot", action="store_true",
                        help="run the functional smoke under an admitted parent with an available slot")
    raise SystemExit(main(shared_slot=parser.parse_args().shared_slot))
