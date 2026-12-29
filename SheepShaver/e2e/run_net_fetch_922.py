#!/usr/bin/env python3
"""Local HTTP/IE5 outcome lane, v02.28 x default guest VM policy x private installed 9.2.2 copy.

#3451: the default arm follows the emulator's scoped VM default (guest-controlled, VM on, on
this 256 MiB exact-v02.28 Coherent profile) and accepts either published policy with the
witness it implies (sse2e/vm_policy.py); --coherent-vmon pins explicit NS_M18_GUEST_VM_OFF=0.

No external DNS or internet is scored. The loopback fixture returns a nonce-bearing
page only at this run's URL. HTTP success requires its exact server GET and a
completed response carrying this run's token, size and body digest. The disconnected
control needs a current UIDUMP IE connection error and no GET. This is not a
benchmark, HTTPS qualification, or a general browser compatibility test.

Guest Software Update (#3011, #3473): the installed 9.2.2 disks schedule a weekly Software Update
check (the productivity disk: Saturday from 18:07 local), and while its Engine runs the guest
abandons a confirmed Shut Down, so this lane's authentic Shut Down failed every Saturday evening
(#3473: Return confirmed the dialog, `Software Update Engine` came to the front, no OP_POWEROFF).
Like run_apps_922.py, the lane declares `--guest-su-schedule off` by default: the PRIVATE clone's
schedule weekday mask is cleared before boot (sse2e/guest_software_update.py; the source disk is
never written) and the verdict line says `su_schedule=`. `as-installed` boots the clone unedited.

IE home page (#3608, #3634): the installed disk's IE home page is `http://livepage.apple.com/`.
IE fetches it at launch and, through slirp, raises a modal "Security failure" Error before the
lane can address the window. The lane used to press Return blindly at whatever came first. It now
declares `--ie-home-page blank` by default: the PRIVATE clone's home page is set to about:blank
(sse2e/guest_ie_homepage.py), IE opens an ordinary document, and launch sends no key to IE. Any
startup modal stops the run UNMEASURED. The verdict line says `ie_home=`.

SheepSSL (#3757): the lane pins `NS_SHEEPSSL=0` (`--sheepssl off`) by default so the plain HTTP
GMAC/slirp contract stays isolated. Pass `--sheepssl on` to test with the bridge enabled using a
run-private `NS_SHEEPSSL_DIR`.
"""
from __future__ import annotations

import argparse
from contextlib import contextmanager, suppress
from dataclasses import dataclass
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
import hashlib
import importlib.util
from pathlib import Path
import re
import secrets
import shutil
import subprocess
import sys
import threading
import time
from typing import Any
from urllib.request import urlopen

from sse2e import (
    drive,
    fast_path,
    finder as finder_mod,
    guards,
    guest_ie_homepage as ie_home,
    guest_software_update as gsu,
    journey,
    native_nvram,
    observe,
    session,
    uidump,
    vm_policy,
    waits,
)
from sse2e.process_census import CensusUnmeasured
from sse2e.driver import UiDriver
from sse2e.session import (
    BootAdmissionError,
    LifecycleLeaseError,
    SlotRunner,
    classify_lease_refusal,
    file_sha256,
)

HERE = Path(__file__).resolve().parent
TOOLS = HERE.parent / "tools"
PROFILE = "newworld-native-product-v0228"
# #2851 New Classic census: NS_E2E_CENSUS_PROFILE swaps the product profile for an
# explicitly named profile (e.g. newclassic-*) so the same runner can score New Classic. Unset (the
# default, and every product/gate run) leaves PROFILE byte-identical. It does NOT make the
# runner's product-only witnesses ([VM-STATE] policy, GMAC, cutover) apply to newclassic;
# a failure on those is a contract mismatch, not a guest result.
PROFILE = os.environ.get("NS_E2E_CENSUS_PROFILE") or PROFILE
_spec = importlib.util.spec_from_file_location("screen_verdict", TOOLS / "ss-screen-verdict.py")
_screen = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_screen)
ERROR_RE = re.compile(r"could not.{0,50}(?:connect|open)|cannot.{0,50}(?:connect|open)|"
                      r"connection (?:failure|failed)|server.{0,40}(?:not (?:be )?found|unavailable)",
                      re.IGNORECASE | re.DOTALL)
COHERENT_VMON_ENV = {
    "NS_M18_GUEST_VM_OFF": "0",
}


def arm_witness_failures(log: str, *, coherent_vmon: bool = False) -> list[str]:
    """Check arm-specific VM/architecture log witnesses for net-fetch-922.

    #3451: the default arm accepts either published policy, each with its own witness (this
    installed disk asks for VM, so hybrid must decline it and guest-controlled must start it).
    A guest-controlled run, by default or by --coherent-vmon, also needs the Coherent VM-on
    receipts. --coherent-vmon additionally requires the guest-controlled policy itself.
    """
    failures: list[str] = []
    if "[SYSV] osVersion=0x0922" not in log:
        failures.append("arm witness missing: [SYSV] osVersion=0x0922")
    failures += [f"arm witness: {r}" for r in vm_policy.policy_failures(
        log, expect=vm_policy.GUEST_CONTROLLED if coherent_vmon else None, disk_asks_for_vm=True)]
    if coherent_vmon or vm_policy.read(log).policy == vm_policy.GUEST_CONTROLLED:
        for witness in (
            "[ARCHITECTURE] architecture=coherent",
            "[VM-STATE] state=guest-controlled",
            "[WP3-EDP]",
            "[XLATE] VM-SHADOW DECLINED",
        ):
            if witness not in log:
                failures.append(f"arm witness missing: {witness}")
    return failures


class Fixture:
    """Bind port zero once, retaining the listener through the guest observation.

    A host health GET proves the listener is live, but has a different path and
    cannot satisfy the guest receipt. No file server or arbitrary path access.
    """
    def __init__(self, artifacts: Path, token: str):
        self.path = f"/fetch-{token}"
        self.rows: list[dict] = []
        self.lock = threading.Lock()
        self.body = (f"<html><head><title>Local HTTP fixture RUN {token}</title></head>"
                     f"<body><h1>NEW SHEEP</h1><h1>NETWORK OK</h1>"
                     f"<h2>RUN {token}</h2></body></html>\r\n").encode("ascii")
        self.body_sha256 = hashlib.sha256(self.body).hexdigest()
        fixture = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.0"

            def do_GET(self):
                status = 200 if self.path in (fixture.path, "/health") else 404
                body = fixture.body if self.path == fixture.path else b"health\n"
                # Only a completed write/flush can qualify the HTTP response.
                # A GET logged before a broken pipe would otherwise pass a
                # transfer that never sent the nonce-bearing page.
                sent, error = False, None
                try:
                    self.send_response(status)
                    self.send_header("Content-Type", "text/html; charset=us-ascii")
                    self.send_header("Content-Length", str(len(body)))
                    self.send_header("Cache-Control", "no-store")
                    self.end_headers()
                    written = self.wfile.write(body)
                    self.wfile.flush()
                    if written != len(body):
                        raise OSError(f"short response write: {written}/{len(body)}")
                    sent = True
                except OSError as exc:
                    error = str(exc)
                row = {"method": "GET", "path": self.path, "status": status,
                       "bytes": len(body), "response_sent": sent,
                       "response_token": token if self.path == fixture.path else None,
                       "body_sha256": hashlib.sha256(body).hexdigest(),
                       "response_error": error, "peer": self.client_address[0],
                       "user_agent": self.headers.get("User-Agent", ""), "time": time.time()}
                with fixture.lock:
                    fixture.rows.append(row)
                    with (artifacts / "server.jsonl").open("a") as stream:
                        stream.write(json.dumps(row) + "\n")

            def log_message(self, *_):
                pass

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.port = self.server.server_port
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        (artifacts / "page.html").write_bytes(self.body)

    def __enter__(self):
        self.thread.start()
        self.health()
        return self

    def health(self):
        with urlopen(f"http://127.0.0.1:{self.port}/health", timeout=3) as response:
            if response.status != 200 or response.read() != b"health\n":
                raise RuntimeError("fixture health check failed")

    def receipts(self):
        with self.lock:
            return [dict(row) for row in self.rows if row["path"] == self.path]

    def __exit__(self, *_):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=3)


def type_url(vnc, url: str):
    # Literal / works on both transports. vncdotool names it fslash,
    # which the native console does not recognize. US : needs an explicit
    # Shift edge on this SDL/ADB path. A malformed URL would test no network.
    events = []
    for char in url:
        key = "shift-;" if char == ":" else char
        vnc.key(key)
        events.append(key)
        time.sleep(.08)
    for modifier in ("shift", "super"):
        vnc.key_up(modifier)
    return {"url": url, "keys": events, "complete": True,
            "source": "completed console key calls; transport echo, not guest readback"}


def chord(vnc, key):
    vnc.key(key)
    vnc.key_up("super")


def _shared_boot_admission() -> dict[str, object]:
    """Verify outer boot admission via ``sse2e.session``.

    These outcome-only lanes (net-fetch, printer, SheepSSL) run under shared or
    exclusive admission, so exclusive is always allowed here.  #62 review: keying
    allow_exclusive on the NS_BOOT_ADMITTED marker refused a live exclusive
    holder whose marker was absent (`ns_flock.py run` without --admit-env, or a
    stripped environment).  Shared-only lanes (VM-on Photoshop) call
    ``session._shared_boot_admission()`` directly and keep refusing exclusive.
    """
    return session._shared_boot_admission(allow_exclusive=True)


def _clone_disk(source: Path, output: Path) -> Path:
    return session.clone_disk(source, output)


def _validate_provenance(runner: SlotRunner):
    return journey.validate_provenance(runner)


def _await_finder_answers(runner: SlotRunner, timeout: float = 90.0) -> float:
    started = time.monotonic()
    try:
        waits.wait_until(
            lambda remaining: uidump.snapshot(
                runner.dump_dir, timeout=min(5.0, max(0.05, remaining))
            ),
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


def finder_snapshot_transport(runner) -> session.FilePollSnapshotTransport:
    """Snapshot source for Finder navigation: foreground-qualified when the boot armed it.

    An ordinary Backend A snapshot is served from the guest idle hook and describes
    whichever process is *current* there, not the front one. Control Strip Extension
    (and Folder Actions) routinely hold that point while Finder is front, and their
    replies show an untitled window and an empty menu bar. #64 measured runs of these
    lasting 6 s and over 20 s after `Applications (Mac OS 9)` had opened, so an
    ordinary-snapshot wait timed out on a correctly opened folder. A `foreground-v1`
    request is deferred in the guest until current and front agree, so each reply
    describes Finder's own windows (UI-INTROSPECTION.md, "Qualified foreground
    snapshots").

    Bound: qualified only when the boot's launch env set the guest gate
    `NS_UI_FOREGROUND_SNAPSHOT=1` (see `_foreground_gate_armed`); without the gate the
    guest refuses a qualified request, so other callers keep the ordinary request. This
    chooses which process the reply describes; it does not loosen any predicate or
    timeout, and an unqualified or refused reply still cannot satisfy a Finder wait.
    """
    return session.FilePollSnapshotTransport(runner.dump_dir, qualified=_foreground_gate_armed(runner))


FOREGROUND_GATE = "NS_UI_FOREGROUND_SNAPSHOT=1"


def _foreground_gate_armed(runner) -> bool:
    """True when the guest was launched with the foreground-snapshot gate.

    Prefers the slot's recorded launch env (what the emulator actually received; one
    space-separated `env=` line) over the env the harness asked for. Falls back to
    `runner.extra_env` only when no launch record exists (offline fakes; an unreadable
    or malformed `launch` file). A lost or unbound lease (`LifecycleLeaseError`) is not
    caught: it is a harness fault the lane scores FATAL-HARNESS, not a reason to guess.
    """
    metadata = getattr(runner, "launch_metadata", None)
    if callable(metadata):
        try:
            recorded = metadata().get("env")
        except (OSError, ValueError):
            recorded = None
        if recorded is not None:
            return FOREGROUND_GATE in recorded.split()
    env = getattr(runner, "extra_env", None) or {}
    return env.get("NS_UI_FOREGROUND_SNAPSHOT") == "1"


@contextmanager
def finder_navigation_unmeasured():
    """Qualified Finder navigation that cannot authenticate its owner is UNMEASURED.

    A qualified reply whose Process Manager identity is missing, partial or changed
    raises `CensusUnmeasured`. That says the instrument could not establish who owns
    the screen, not that Finder failed, so it becomes `ObservationUnavailable`, which
    both lanes' catch-alls score UNMEASURED (as `launch_ie5` already does). Waits that
    time out on an authenticated Finder still raise their own errors and score FAIL.
    """
    try:
        yield
    except CensusUnmeasured as exc:
        raise ObservationUnavailable(f"Finder navigation owner unmeasured: {exc}") from exc


def finder_navigation_driver(runner, vnc, artifacts, *, guards_pipeline=None) -> UiDriver:
    """UiDriver for Finder folder navigation over `finder_snapshot_transport`."""
    return UiDriver(
        session=runner,
        vnc=vnc,
        snapshot_transport=finder_snapshot_transport(runner),
        dump_dir=runner.dump_dir,
        artifacts_dir=artifacts,
        guard_pipeline=guards_pipeline,
        clock=time.monotonic,
        sleep=time.sleep,
    )


def open_browser_folders(runner, vnc, artifacts, components):
    # Saved windows and background extensions can interleave with Finder idle.
    # Converge to Desktop and open each folder component structurally via sse2e.finder.
    driver = finder_navigation_driver(runner, vnc, artifacts)
    with finder_navigation_unmeasured():
        finder_mod.close_to_desktop(driver, timeout=60.0)
        for index, component in enumerate(components):
            parent = "Desktop" if index == 0 else components[index - 1]
            selection = component.split(" (", 1)[0]
            if index == 0:
                selection = selection.split(" ", 1)[0]
            finder_mod.open_item(
                driver,
                component,
                selection_name=selection,
                parent_title=parent,
                key_delay=0.1,
                timeout=20.0,
            )
            capture_evidence(vnc, artifacts, f"folder-{index}.png")


def score_fetch(rows: list[dict], token: str, body_sha256: str, body_bytes: int) -> bool:
    """The exact request AND completed response qualify the HTTP transfer.

    The digest/token belong to this fixture's generated response, not text from
    the browser's address or a stale page. Health and partial writes cannot pass.
    This proves a sent response; it does not assert that every body pixel painted.
    """
    if not re.fullmatch(r"[0-9]{8}", token) or not re.fullmatch(r"[0-9a-f]{64}", body_sha256):
        return False
    return any(row.get("method") == "GET" and row.get("status") == 200
               and row.get("path") == f"/fetch-{token}"
               and row.get("response_sent") is True
               and row.get("response_token") == token
               and row.get("body_sha256") == body_sha256
               and row.get("bytes") == body_bytes and body_bytes > 0
               for row in rows)


def score_disconnected(rows: list[dict], text: str, token: str) -> bool:
    """No GET alone cannot qualify a control: require THIS guest's error text."""
    normalized = " ".join(text.upper().split())
    current = bool(token) and re.search(rf"(?<!\d){re.escape(token)}(?!\d)", normalized) is not None
    failed = all(phrase in normalized for phrase in
                 ("THE ATTEMPT TO LOAD", "ACCESSING URL:", "FAILED"))
    return (current and not rows and
            (bool(ERROR_RE.search(normalized)) or failed))


SU_MODES = ("off", "as-installed")


def _apply_su_schedule(mode: str, source: Path, media: Path, result: dict) -> None:
    """The lane's declared Software Update step on its PRIVATE clone (#3011, #3473).

    WHY (technical): the source disk's weekly Software Update check makes the guest abandon a
    confirmed Shut Down while its Engine runs; clearing the weekday mask in the clone's 'scpp'
    record stops the Scheduler launching it, so the authentic Shut Down this lane requires is
    measured on every date. WHY (plain): without it the lane failed every Saturday evening for a
    Mac OS feature, not an emulator fault. Only "off" edits, only the clone; an edit that cannot be
    verified is refused (UNMEASURED), never presented as applied.
    """
    result["guest_su_schedule"] = mode
    if mode != "off":
        result["su_schedule_edit"] = None
        return
    try:
        result["su_schedule_edit"] = gsu.apply_off(media, source=source)
    except gsu.ScheduleError as exc:
        raise ObservationUnavailable(f"cannot apply --guest-su-schedule off: {exc}") from None


def su_token(result: dict) -> str:
    """`su_schedule=...` for the verdict line."""
    if result.get("guest_su_schedule") == "off" and result.get("su_schedule_edit") is None:
        return "su_schedule=off-not-applied"
    edit = result.get("su_schedule_edit") if result.get("guest_su_schedule") == "off" else None
    return gsu.summary_token(edit)


IE_HOME_MODES = ("blank", "as-installed")


def _apply_ie_home(mode: str, source: Path, media: Path, result: dict) -> None:
    """The lane's declared IE home-page step on its PRIVATE clone (#3608, #3634).

    WHY: launch no longer dismisses dialogs, so the installed home page's startup Error would
    stop every run. An edit that cannot be verified is refused (UNMEASURED), never presented as
    applied. `as-installed` boots the clone's home page unedited and is expected to stop at the
    startup Error.
    """
    result["ie_home_page"] = mode
    result["ie_home_edit"] = None
    if mode != "blank":
        return
    try:
        result["ie_home_edit"] = ie_home.apply_blank(media, source=source)
    except ie_home.HomePageError as exc:
        raise ObservationUnavailable(f"cannot apply --ie-home-page blank: {exc}") from None


def ie_home_token(result: dict) -> str:
    """`ie_home=...` for the verdict line."""
    if result.get("ie_home_page") == "blank" and result.get("ie_home_edit") is None:
        return "ie_home=blank-not-applied"
    return ie_home.summary_token(result.get("ie_home_edit"))


class ObservationUnavailable(RuntimeError):
    """A control lacks its guest-side observation; this is unmeasured, not success."""


def capture_evidence(vnc, artifacts: Path, name: str) -> bool:
    """Screenshots are advisory, while loss of the exact lease always refuses."""
    try:
        vnc.capture(str(artifacts / name))
        return True
    except LifecycleLeaseError:
        raise
    except Exception as exc:
        save_json(artifacts / f"{name}.capture-error.json", {"error": str(exc), "advisory": True})
        return False


def _check_dialog_text_gate(launch_env: dict, gmac_off: bool) -> None:
    """The recorded launch must carry NS_UI_DIALOG_TEXT=1 on the control arm and only there.

    WHY: the control scores only reader text, and the positive arm must stay the
    unchanged lane. A launch that disagrees with its arm is a harness fault.
    """
    if (launch_env.get("NS_UI_DIALOG_TEXT") == "1") != bool(gmac_off):
        raise RuntimeError("launch dialog-text gate does not match the arm")


def control_dialog_text(snap, front) -> tuple[dict, str]:
    """IE's connection-error text, only from the authentic static-text reader (#3643).

    IE draws the message in a static item whose DITL text is empty, so no
    ParamText/TERecord/ControlRecord live source carries it. The text counts
    only when `uidump.qualified_dialog_text` accepts a COMPLETE reply bound to
    this snapshot's nonce and to the current front active DialogPtr. A refusal
    is recorded, never replaced by OCR or the DITL template. This does not
    establish which control the user would click; it only reads the message.
    """
    raw = snap.raw.get("dialogText")
    record = {"requested": True, "status": None, "reason": None, "windowPtr": None,
              "nonce": None, "qualified": False, "refusal": None}
    if isinstance(raw, dict):
        record.update(status=raw.get("status"), reason=raw.get("reason"),
                      windowPtr=raw.get("windowPtr"), nonce=raw.get("nonce"))
    if not (front and front.active and front.visible and not front.suspect and front.is_dialog):
        record["refusal"] = "no current front active dialog"
        return record, ""
    try:
        texts = uidump.qualified_dialog_text(snap, front)
    except CensusUnmeasured as exc:
        record["refusal"] = str(exc)
        return record, ""
    record.update(qualified=True, texts=texts)
    return record, " ".join(texts)


def guest_observation(runner, artifacts: Path, stem: str, *, dialog_text: bool = False) -> dict:
    """Read one fresh nonce-bound UIDUMP; unavailable text permits the input/GET fallback.

    Every operation remains lease checked. UIDUMP does not expose all of IE's
    custom controls, so missing address text is recorded, never reconstructed.
    The authoritative positive HTTP result comes from the server response.
    `dialog_text` (the --gmac-off control's post-submit frames only) adds the
    qualified foreground request with `dialogText: static-v1`; the guest also
    needs its NS_UI_DIALOG_TEXT=1 launch gate, set only on that arm.
    """
    runner.verify(require_live=True)
    try:
        if dialog_text:
            with uidump.foreground_snapshots(), uidump.dialog_text_snapshots():
                snap = uidump.snapshot(runner.dump_dir, timeout=2.0)
        else:
            snap = uidump.snapshot(runner.dump_dir, timeout=2.0)
    except LifecycleLeaseError:
        raise
    except (TimeoutError, OSError, RuntimeError, ValueError) as exc:
        runner.verify(require_live=True)
        record = {"status": "unavailable", "reason": str(exc), "address": None,
                  "title": None, "error_text": ""}
        if dialog_text:
            record["dialog_text"] = {"requested": True, "qualified": False,
                                     "refusal": "snapshot unavailable"}
    else:
        runner.verify(require_live=True)
        save_json(artifacts / f"{stem}.uidump.json", snap.raw)
        front = snap.front_window()
        # Only a unique focused, live TERecord can identify the address edit.
        # Authored DITL strings and other controls are not typed URL readback.
        edits = [item.live.text for item in (front.items if front and front.active and front.visible
                                             and not front.suspect else [])
                 if item.type == "editText" and item.live_state == "live"
                 and item.live is not None and item.live.source == "TERecord"
                 and item.live.focused is True and isinstance(item.live.text, str)
                 and not item.hidden and item.on_screen is True]
        address = edits[0] if len(edits) == 1 else None
        error_text = ""
        if front and front.active and front.visible and not front.suspect and front.is_dialog:
            # ParamText expansion is the guest's current dialog text. A template
            # containing ^0, a background window or a suspect item cannot qualify.
            error_text = " ".join(item.text for item in front.items
                if item.live_state == "live" and item.live is not None
                and item.live.source in ("ParamText", "TERecord", "ControlRecord")
                and item.live.complete is not False and not item.hidden)
        record = {"status": "readable", "address": address,
                  "address_status": "readable" if address is not None else "not-exposed",
                  "title": front.title if front else None, "error_text": error_text,
                  "nonce": snap.raw.get("nonce"), "ticks": snap.raw.get("ticks")}
        if dialog_text:
            record["dialog_text"], static_text = control_dialog_text(snap, front)
            if static_text:
                record["error_text"] = " ".join(t for t in (error_text, static_text) if t)
    save_json(artifacts / f"{stem}.observation.json", record)
    return record


def save_json(path: Path, data):
    path.write_text(json.dumps(data, indent=2, default=str) + "\n")


def _native_check(native: native_nvram.LaunchInputs, log: str, result: dict) -> None:
    """HTTP success also needs its own admitted arm and stopped native bank.

    A page can load on the legacy path too. Missing arm/Store evidence is
    unmeasured; a readable invalid Store after clean shutdown is a failure.
    Neither witness replaces the token-bound GET and completed-response checks.
    """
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


def _ie_document(snap: uidump.Snapshot) -> bool:
    owner = snap.foreground_process
    front = snap.front_window()
    return bool(
        owner and owner.named("Internet Explorer") and owner.type_hex == "4150504c"
        and owner.signature_hex == "4d534945" and snap.nonce
        and snap.raw.get("modalActive") is False and snap.front_window_is_dialog_record is False
        and front and front.window_class == "document" and not front.is_dialog
        and front.active and front.visible and not front.collapsed and not front.suspect
        and finder_mod.is_nondegenerate_window(front)
    )


@dataclass(frozen=True)
class IeDocument:
    snapshot: uidump.Snapshot
    confirmed_log: str


def _document_app_matches(snap, log, *, since=0, after_tick=-1):
    # The relay can split any write, even the APP tag or the last digit of a
    # tick. Only a newline closes the observation used to authorize input.
    if not log.endswith("\n"):
        return False
    rows = log.split("\n")[since:]
    event = next((observe.parse_app(line) for line in reversed(rows) if "[APP]" in line), None)
    front = snap.front_window()
    pointer = front._d.get("ptr")
    ticks = snap.raw.get("ticks")
    return bool(event and event.app == "Internet Explorer" and not event.modal
                and event.win and event.title == front.title and type(ticks) is int
                and after_tick < event.ticks <= ticks
                and isinstance(pointer, str) and re.fullmatch(r"0x[0-9a-fA-F]+", pointer)
                and int(pointer, 16) == int(event.win, 16) != 0)


def _inside(inner: dict, outer: dict) -> bool:
    return (outer["left"] <= inner["left"] < inner["right"] <= outer["right"]
            and outer["top"] <= inner["top"] < inner["bottom"] <= outer["bottom"])


AUTOCOMPLETE_TOP_BAND = 96


def _ie_autocomplete_over(snap: uidump.Snapshot, document: uidump.Snapshot) -> bool:
    """IE's address AutoComplete list in front of the unchanged qualified document.

    WHY (technical): typing into IE5's address field opens an untitled, non-modal
    document-class window holding the completion rows, just below the field. The live
    run at ns3634-runner-live.fwzH saw it in front at the submit check (0x0e9905b0, 428x21
    struct, inside about:blank's content) with the document itself one layer behind.
    WHY (plain): without this the pre-Return check refused every real fetch, because
    typing a URL always opens that list.
    Not established: what the rows are. Return is the same key the lane always sent at
    this point, and only the fixture's exact GET scores the fetch. The shape is narrow on
    purpose: untitled, non-dialog, inside the document's content, the same document
    directly behind. A dialog, a titled window or a different document still refuses.
    The popup's top must also lie in the band below the document's content top where the
    address field sits (observed offset 64 px; AUTOCOMPLETE_TOP_BAND allows 96). That band
    comes from one live sample: a different toolbar layout would refuse (UNMEASURED),
    never pass. The list's height is not bounded, because its row count varies with history.
    """
    doc = document.front_window()
    if snap.front_index != 0 or len(snap.windows) < 2 or doc is None:
        return False
    popup, behind = snap.windows[0], snap.windows[1]
    p, b = popup._d, behind._d
    try:
        return bool(
            popup.title == "" and p.get("windowClass") == "document" and p.get("modality") == "none"
            and not popup.is_dialog and popup.visible and not popup.collapsed
            and isinstance(p.get("ptr"), str) and p["ptr"] != doc._d["ptr"]
            and _inside(p["structBounds"], doc._d["contentBounds"])
            and p["structBounds"]["top"] - doc._d["contentBounds"]["top"] <= AUTOCOMPLETE_TOP_BAND
            and b.get("ptr") == doc._d["ptr"] and behind.title == doc.title
            and behind.visible and not behind.collapsed and not behind.is_dialog
        )
    except (KeyError, TypeError):
        return False


def _require_same_ie_document(driver, previous, pipeline, step, *, allow_autocomplete=False):
    # IE's address bar is a custom control. Cmd-L may leave the very same
    # document in front, but a delayed startup Error can also take focus.
    # Check the qualified process and window again before sending input.
    confirmed = previous.confirmed_log
    previous = previous.snapshot

    def same(snap):
        nonlocal confirmed
        if not (_ie_document(snap) and snap.foreground_process == previous.foreground_process
                and (snap.front_window()._d.get("ptr") == previous.front_window()._d["ptr"]
                     or (allow_autocomplete and _ie_autocomplete_over(snap, previous)))
                and snap.nonce != previous.nonce
                and type(snap.raw.get("ticks")) is int and snap.raw["ticks"] >= previous.raw["ticks"]):
            raise ObservationUnavailable(f"{step}: IE document changed")
        log = driver.session.log_text()
        if not log.startswith(confirmed):
            raise ObservationUnavailable(f"{step}: IE document log replaced")
        if not _document_app_matches(snap, log):
            return False
        confirmed = log
        return True

    try:
        with uidump.foreground_snapshots():
            snap = driver.wait_for(same, step=step, timeout=5.0, guards_pipeline=pipeline)
        return IeDocument(snap, confirmed)
    except (waits.WaitTimeoutError, CensusUnmeasured) as exc:
        raise ObservationUnavailable(str(exc)) from exc


def launch_ie5(
    driver: UiDriver,
    runner: Any,
    vnc: Any,
    artifacts: Path,
    *,
    folder_title: str,
    guards_pipeline: guards.GuardPipeline,
) -> IeDocument:
    """Return a qualified IE document, or stop before further input."""
    def finder_folder(snap):
        return (snap.foreground_process is not None and snap.front_window_is_dialog_record is False
                and finder_mod.front_window_matches(snap, title=folder_title))

    try:
        with uidump.foreground_snapshots():
            folder = driver.wait_for(finder_folder, step="ie_folder_focus_precheck",
                                     timeout=15.0, guards_pipeline=guards_pipeline)
        vnc.type_text("Internet Explorer", delay=0.08)
        # PRIM gap before Cmd-O (READINESS-WAITS.md §3): Finder selection is unobservable
        # across folder views; convergence begins immediately after Cmd-O below.
        time.sleep(uidump.FINDER_SELECT_SETTLE)
        with uidump.foreground_snapshots():
            selected = driver.wait_for(finder_folder, step="ie_folder_before_open",
                                       timeout=5.0, guards_pipeline=guards_pipeline)
        folder_ticks = selected.raw.get("ticks")
        if (type(folder_ticks) is not int or type(folder.raw.get("ticks")) is not int
                or folder_ticks < folder.raw["ticks"] or not selected.nonce or selected.nonce == folder.nonce
                or selected.foreground_process != folder.foreground_process
                or not selected.front_window() or not folder.front_window()
                or not selected.front_window()._d.get("ptr")
                or selected.front_window()._d["ptr"] != folder.front_window()._d.get("ptr")):
            raise ObservationUnavailable("Finder launch window changed during selection")
        # Finder selection may produce APP lines. Start observing at Cmd-O.
        prefix = runner.log_text()
        since = len(prefix.splitlines())
        chord(vnc, "super-o")
        waits.wait_for_app_event(
            runner.log_text,
            lambda e: e.app == "Internet Explorer" and e.ticks > folder_ticks,
            cursor=since,
            step="ie_launch",
            timeout=60.0,
            guards_pipeline=guards_pipeline,
            session=runner,
            artifacts_dir=artifacts,
            clock=time.monotonic,
            sleep=time.sleep,
        )
    except waits.WaitTimeoutError as exc:
        raise RuntimeError("IE did not launch") from exc
    except CensusUnmeasured as exc:
        raise ObservationUnavailable(str(exc)) from exc

    confirmed = prefix

    def initial_window(snap: uidump.Snapshot) -> bool:
        nonlocal confirmed
        if snap.front_dialog() or snap.modal_active or snap.front_window_is_dialog_record is True:
            # The captured Error and the proposed welcome have no qualified
            # distinguishing text/action. Retain the surface without dismissing it.
            save_json(artifacts / "ie-startup-modal.json", snap.raw)
            capture_evidence(vnc, artifacts, "ie-launched.png")
            raise ObservationUnavailable("IE startup modal has no qualified dismissal")
        if not _ie_document(snap) or snap.nonce in (folder.nonce, selected.nonce):
            return False
        log = runner.log_text()
        if not log.startswith(prefix):
            raise ObservationUnavailable("IE startup log replaced")
        if not _document_app_matches(snap, log, since=since, after_tick=folder_ticks):
            return False
        confirmed = log
        return True

    try:
        with uidump.foreground_snapshots():
            initial = waits.wait_for_snapshot(
                driver._snapshot_for_wait,
                initial_window,
                step="ie_initial_window",
                timeout=15.0,
                guards_pipeline=guards_pipeline,
                session=runner,
                artifacts_dir=artifacts,
                capture_bundle_on_failure=False,
                clock=time.monotonic,
                sleep=time.sleep,
            )
    except (waits.WaitTimeoutError, CensusUnmeasured) as exc:
        raise ObservationUnavailable(str(exc)) from exc
    capture_evidence(vnc, artifacts, "ie-launched.png")
    return IeDocument(initial, confirmed)


def quit_ie5(
    driver: UiDriver,
    runner: Any,
    vnc: Any,
    artifacts: Path,
    *,
    guards_pipeline: guards.GuardPipeline,
) -> dict[str, object]:
    """Quit IE5 toward Finder under ``foreground-v1`` without swallowing ``DSErrGuard`` trips."""
    # Pass app_name=None because Finder keeps the "Internet Explorer 5" folder open.
    # Tolerate FinderQuitError / WaitTimeoutError so authentic shutdown and AF0 DSErr
    # checks still run, but record an explicit receipt instead of silently swallowing it;
    # DSErrGuard and other fatal guard trips must propagate.
    quit_since = len(runner.log_text().splitlines())
    try:
        with uidump.foreground_snapshots():
            finder_mod.quit_to_finder(
                driver,
                session=runner,
                vnc=vnc,
                app_name=None,
                avoid_titles=(),
                quit_action=lambda: chord(vnc, "super-q"),
                save_policy="discard",
                settle_frames=2,
                timeout=15.0,
                guards_pipeline=guards_pipeline,
                qualified=True,
            )
        quit_lines = runner.log_text().splitlines()[quit_since:]
        tail_events = [
            ev
            for ln in quit_lines
            if (ev := observe.parse_app(ln)) is not None
        ]
        if tail_events and "internet explorer" in tail_events[-1].app.casefold():
            waits.wait_for_app_event(
                runner.log_text,
                lambda ev: ev.app == "Finder" and not ev.modal,
                cursor=quit_since + len(quit_lines),
                step="ie_quit_app_event",
                timeout=5.0,
                guards_pipeline=guards_pipeline,
                session=runner,
                artifacts_dir=artifacts,
                capture_bundle_on_failure=False,
                clock=time.monotonic,
                sleep=time.sleep,
            )
    except (finder_mod.FinderQuitError, waits.WaitTimeoutError) as exc:
        with suppress(Exception):
            capture_evidence(vnc, artifacts, "ie-quit-timeout.png")
        receipt: dict[str, object] = {
            "outcome": "timeout",
            "qualified": True,
            "error_type": type(exc).__name__,
            "error": str(exc),
        }
        with suppress(OSError):
            (artifacts / "ie-quit-receipt.json").write_text(
                json.dumps(receipt, indent=2, sort_keys=True) + "\n"
            )
        print(
            f"  [warn] IE5 quit did not settle before shutdown ({type(exc).__name__}: {exc})",
            flush=True,
        )
        return receipt
    return {"outcome": "settled", "qualified": True}


def arm_launch_env(
    gmac_off: bool,
    coherent_vmon: bool,
    sheepssl: str = "off",
    sheepssl_dir: Path | None = None,
) -> dict[str, str]:
    """Guest launch env. Only the --gmac-off control arms the static-text reader.

    NS_UI_DIALOG_TEXT=1 lets the guest run GetDialogItemText on an explicit
    request (#3643). The positive arm is scored by the HTTP receipt and keeps
    its launch env unchanged, so it never runs those guest calls. SheepSSL is
    pinned off (`NS_SHEEPSSL=0`) unless `--sheepssl on` opts in (#3757).
    """
    env = {
        "NS_UI_AUTH": "1",
        "NS_INPUT_LOCKOUT": "1",
        "NS_M18_ATAPI_DEVICE": "1",
        # slirp_dest_blocked() (SheepShaver/src/slirp/tcp_subr.c, PR #129) refuses
        # guest TCP connections to 10.0.2.2:<port> unless opted in. This lane fetches
        # exclusively from its own ephemeral loopback HTTP fixture; --gmac-off still
        # disables GMAC via NS_NW_GMAC=0.
        "NS_SLIRP_ALLOW_HOST_LOOPBACK": "1",
    }
    env["NS_UI_FOREGROUND_SNAPSHOT"] = "1"
    if sheepssl == "on":
        env["NS_SHEEPSSL"] = "1"
        if sheepssl_dir is not None:
            env["NS_SHEEPSSL_DIR"] = str(sheepssl_dir)
    elif sheepssl == "off":
        env["NS_SHEEPSSL"] = "0"
    else:
        raise ValueError(f"unsupported sheepssl mode: {sheepssl!r}")
    if coherent_vmon:
        env.update(COHERENT_VMON_ENV)
    if gmac_off:
        env["NS_NW_GMAC"] = "0"
        env["NS_UI_DIALOG_TEXT"] = "1"
    return env


def run(args) -> int:
    artifacts = args.artifact_dir.resolve()
    # Only the creator's fresh bundle may predate the wrapped child. An old
    # result/work directory must still refuse so two runs cannot share evidence.
    wrapped_fresh = (native_nvram.wrapped() and artifacts.is_dir()
                     and [p.name for p in artifacts.iterdir()] == ["native-nvram"])
    artifacts.mkdir(parents=True, exist_ok=wrapped_fresh)
    coherent_vmon = bool(getattr(args, "coherent_vmon", False))
    arm_desc = ("v02.28 x Coherent VM-on (explicit) x private installed 9.2.2 copy"
                if coherent_vmon else
                "v02.28 x default VM policy (#3451) x private installed 9.2.2 copy")
    sheepssl_mode = getattr(args, "sheepssl", "off")
    result = {"schema_version": 1, "verdict": "UNMEASURED", "profile": PROFILE,
              "arm": arm_desc, "coherent_vmon": coherent_vmon, "sheepssl": sheepssl_mode,
              "claim_class": "functional / load-recorded / timing-unqualified",
              "control": args.gmac_off, "source": str(args.system.resolve()),
              "browser_path": args.browser_path, "argv": sys.argv}
    runner = vnc = monitor = None
    work = artifacts / "work"
    work.mkdir()
    load = artifacts / "load.log"
    try:
        native = native_nvram.launch_inputs(args.native_nvram)
        result["native_nvram"] = native.record()
        result["admission"] = _shared_boot_admission()
        if not args.system.is_file():
            raise FileNotFoundError(f"installed --system disk absent: {args.system}")
        result["source_sha256"] = file_sha256(args.system)
        media = work / "system.dsk"
        _clone_disk(args.system.resolve(), media)
        _apply_su_schedule(getattr(args, "guest_su_schedule", "off"), args.system.resolve(),
                           media, result)
        _apply_ie_home(getattr(args, "ie_home_page", "blank"), args.system.resolve(), media, result)
        token = str(secrets.randbelow(90000000) + 10000000)
        result["token"] = token
        with Fixture(artifacts, token) as fixture:
            url = f"http://10.0.2.2:{fixture.port}{fixture.path}"
            result.update(url=url, server_port=fixture.port,
                          response_sha256=fixture.body_sha256, response_bytes=len(fixture.body))
            subprocess.run([str(TOOLS / "diagnostics" / "ns-loadgate.sh"), "sample", "--phase", "pre",
                            "--log", str(load)], check=True)
            monitor = subprocess.Popen([str(TOOLS / "diagnostics" / "ns-loadgate.sh"), "monitor", "--log",
                                        str(load), "--interval", "5", "--duration", "360"])
            env = arm_launch_env(args.gmac_off, coherent_vmon,
                                 sheepssl=sheepssl_mode, sheepssl_dir=work / "sheepssl")
            pci_pef = getattr(args, "ether_pci_pef", None)
            if pci_pef is not None:
                pci_pef = pci_pef.resolve(strict=True)
                result["pci_pef_sha256"] = file_sha256(pci_pef)
                env.update(NS_2853_ETHER_NDRV="1", NS_2853_GUEST_IMPORTS="1",
                           NS_2853_PCI_PEF=str(pci_pef))
            runner = SlotRunner(media, artifacts / "ui", args.slot, profile=PROFILE,
                                extra_env=env, timeout=360, slot_exclusive=False,
                                functional_admission=result["admission"].get("mode") == "exclusive",
                                native=native)
            runner.label = f"i2675-fetch-{token}"
            runner.start()
            _, provenance, launch = _validate_provenance(runner)
            result.update(provenance=provenance, launch=launch)
            launch_env = dict(item.split("=", 1) for item in launch["env"].split() if "=" in item)
            if launch_env.get("NS_NW_GMAC") != ("0" if args.gmac_off else "1"):
                raise RuntimeError("launch did not record the requested GMAC arm")
            if pci_pef and any(launch_env.get(k) != env[k] for k in
                               ("NS_2853_ETHER_NDRV", "NS_2853_GUEST_IMPORTS", "NS_2853_PCI_PEF")):
                raise RuntimeError("launch did not record the requested Ethernet PEF")
            _check_dialog_text_gate(launch_env, args.gmac_off)
            if not drive._await_ready(runner, 150):
                raise RuntimeError("Finder READY not observed")
            # The installed disk can switch modes and populate its Desktop after
            # READY. An early console connection retained the old 640x480 geometry
            # in discovery, and input before icon restoration opened DC instead.
            # Connect after that transition, then authenticate every folder open.
            waits.restore_settle(
                12.0,
                reason="post-READY mode switch and Desktop RESTORE settle (READINESS-WAITS.md §5)",
                guards_pipeline=None,
                session=runner,
                capture_bundle_on_failure=False,
                clock=time.monotonic,
                sleep=time.sleep,
            )
            result["finder_answer_s"] = _await_finder_answers(runner, timeout=30)
            vnc = runner.attach_console()
            non_modal_guards = guards.GuardPipeline(
                [guards.DSErrGuard(), guards.DiskRepairGuard(), guards.SoftwareUpdateGuard()]
            )
            driver = UiDriver(
                session=runner,
                vnc=vnc,
                snapshot_transport=session.FilePollSnapshotTransport(runner.dump_dir),
                dump_dir=runner.dump_dir,
                artifacts_dir=artifacts,
                guard_pipeline=non_modal_guards,
                clock=time.monotonic,
                sleep=time.sleep,
            )
            capture_evidence(vnc, artifacts, "ready.png")
            browser_components = args.browser_path.split("/")
            open_browser_folders(runner, vnc, artifacts, browser_components)
            document = launch_ie5(
                driver,
                runner,
                vnc,
                artifacts,
                folder_title=browser_components[-1],
                guards_pipeline=non_modal_guards,
            )
            document = _require_same_ie_document(driver, document, non_modal_guards, "ie_before_location")
            chord(vnc, "super-l")
            capture_evidence(vnc, artifacts, "open-location.png")
            document = _require_same_ie_document(driver, document, non_modal_guards, "ie_before_url")
            result["input_echo"] = type_url(vnc, url)
            capture_evidence(vnc, artifacts, "url-typed.png")
            navigation = guest_observation(runner, artifacts, "typed-url")
            result["navigation"] = navigation
            if navigation["address"] is not None and navigation["address"] != url:
                raise RuntimeError("guest focused address edit contradicts the typed URL")
            # Typing opens IE's AutoComplete list in front of the document (#3634).
            _require_same_ie_document(driver, document, non_modal_guards, "ie_before_submit",
                                      allow_autocomplete=True)
            result["url_submission_time"] = time.time()
            vnc.key("return")
            deadline = time.monotonic() + 75
            observed = False
            frame = 0
            latest_guest = None
            while time.monotonic() < deadline:
                time.sleep(3)
                frame += 1
                # Raw frames and guest title/text are evidence. Neither OCR nor
                # a missing custom-control read can veto a completed HTTP reply.
                capture_evidence(vnc, artifacts, f"fetch-{frame:02}.png")
                latest_guest = guest_observation(runner, artifacts, f"fetch-{frame:02}",
                                                 dialog_text=args.gmac_off)
                rows = fixture.receipts()
                observed = (score_disconnected(rows, latest_guest["error_text"], token)
                            if args.gmac_off else
                            score_fetch(rows, token, fixture.body_sha256, len(fixture.body)))
                if pci_pef:
                    observed = observed and latest_guest["title"] == f"Local HTTP fixture RUN {token}"
                if observed:
                    result["witness_frame"] = f"fetch-{frame:02}.png"
                    break
            fixture.health()  # no-request control needs a live server through its window
            result["requests"] = fixture.receipts()
            result["fetch_observed"] = observed
            result["guest_observation"] = latest_guest
            result["title_matches_response"] = (latest_guest is not None and
                latest_guest["title"] == f"Local HTTP fixture RUN {token}")
            if not observed and args.gmac_off and not result["requests"]:
                refusal = ((latest_guest or {}).get("dialog_text") or {}).get("refusal")
                raise ObservationUnavailable(
                    "no nonce GET, but current UIDUMP connection error is unmeasured"
                    + (f" (dialogText: {refusal})" if refusal else ""))
            if not observed:
                raise RuntimeError("completed exact nonce response (or current UIDUMP control error) not observed")
            if args.gmac_off:
                # The connection error has already been captured and scored.
                # Dismiss its OK dialog before asking IE to Quit; an app-modal
                # connection alert can otherwise consume the shutdown stimulus.
                vnc.key("return")
                with suppress(waits.WaitTimeoutError):
                    waits.wait_for_snapshot(
                        driver._snapshot_for_wait,
                        lambda s: s.front_dialog() is None and not s.modal_active,
                        step="ie_error_dialog_dismissed",
                        timeout=10.0,
                        guards_pipeline=non_modal_guards,
                        session=runner,
                        artifacts_dir=artifacts,
                        capture_bundle_on_failure=False,
                        clock=time.monotonic,
                        sleep=time.sleep,
                    )
            result["ie_quit"] = quit_ie5(
                driver,
                runner,
                vnc,
                artifacts,
                guards_pipeline=non_modal_guards,
            )
            runner.request_shutdown()
            code = runner.wait(45)
            log = runner.log_text()
            if code != 0 or not drive.clean_shutdown(code, log):
                raise RuntimeError(f"authentic shutdown incomplete (exit={code})")
            # Guest AF0 is not a complete health oracle, but a sampled error must
            # never be hidden by a completed HTTP transfer or by a timeout.
            result["dserr"] = _screen.dserr_from_log(log)
            if result["dserr"]["status"] != "clean":
                raise RuntimeError("guest error or unmeasured AF0; inspect emulator.log")
            result["vm"] = vm_policy.read(log).to_dict()
            witness_errors = arm_witness_failures(log, coherent_vmon=coherent_vmon)
            if witness_errors:
                raise RuntimeError("; ".join(witness_errors))
            if not args.gmac_off and "[GMAC-NET] backend=slirp attached=1" not in log:
                raise RuntimeError("default slirp bridge witness missing")
            if pci_pef:
                if ("[ETHER-PCI] guest dispatch and OT bracket returned" not in log or
                        "[ETHER-NDRV] guest-init-return=1" not in log or
                        not re.search(r"^\[GMAC\] summary: reads=0 writes=0 ", log, re.M) or
                        re.search(r"^\[GMAC\] summary: (?:reads=[1-9]|reads=0 writes=[1-9])", log, re.M)):
                    raise RuntimeError("Ethernet IRQ, init or zero-GMAC access witness missing")
            result["tcp_frames"] = {
                direction: re.findall(pattern, log, re.MULTILINE)
                for direction, pattern in (
                    ("tx", rf"^\[GMAC-FRAME\] tx .* ip tcp \d+>{fixture.port}\b.*$"),
                    ("rx", rf"^\[GMAC-FRAME\] rx .* ip tcp {fixture.port}>\d+\b.*$"))}
            result["tcp_frames_advisory"] = "bounded first-64 trace; HTTP receipt is authoritative"
            result["requests"] = fixture.receipts()
            final_fetch = (score_disconnected(result["requests"], latest_guest["error_text"], token)
                           if args.gmac_off else
                           score_fetch(result["requests"], token, fixture.body_sha256, len(fixture.body)))
            if not final_fetch:
                raise RuntimeError("fetch/control receipt changed before guest shutdown")
            _native_check(native, log, result)
            result.update(verdict="PASS", clean_shutdown=True, slot_outcome=runner.slot_outcome())
            (artifacts / "emulator.log").write_text(log)
    except Exception as exc:
        result.update(verdict="FATAL-HARNESS" if isinstance(exc, LifecycleLeaseError)
                      else "UNMEASURED" if isinstance(exc, (FileNotFoundError, native_nvram.Unavailable, ObservationUnavailable)) else "FAIL",
                      error=str(exc))
        if isinstance(exc, LifecycleLeaseError):
            result.update(classify_lease_refusal(runner, exc))
        elif isinstance(exc, BootAdmissionError):
            result["verdict"] = "FATAL-HARNESS"
        if runner is not None and vnc is not None:
            with suppress(Exception):
                capture_evidence(vnc, artifacts, "terminal.png")
    finally:
        if vnc is not None:
            with suppress(Exception):
                vnc.close()
        if runner is not None:
            runner.terminate()
            with suppress(Exception):
                text = runner.report_log(result, refresh=True)
                if text is not None:
                    (artifacts / "emulator.log").write_text(text)
                    result["bootLogReceipts"] = fast_path.receipts(text, runner="net-fetch-922")
            for name in ("launch", "lease.snapshot", "prefs", "verdict", "host-conditions"):
                try:
                    value = runner.read_run_file(name)
                    (artifacts / name).write_text(value)
                except Exception as exc:
                    result.setdefault("artifact_refusals", {})[name] = str(exc)
            (artifacts / "wrapper.log").write_text(runner.wrapper_text())
        if monitor is not None:
            monitor.terminate()
            monitor.wait(timeout=10)
            report = subprocess.run([str(TOOLS / "diagnostics" / "ns-loadgate.sh"), "report", "--phase", "during",
                                     "--log", str(load)], capture_output=True, text=True)
            (artifacts / "load-report.txt").write_text(report.stdout + report.stderr)
        if result.get("source_sha256"):
            result["source_unchanged"] = file_sha256(args.system) == result["source_sha256"]
            if not result["source_unchanged"]:
                result.update(verdict="FATAL-HARNESS", error="source disk changed")
        # Retain failures' private disks for investigation; a green clone is disposable.
        if result["verdict"] == "PASS":
            shutil.rmtree(work)
        save_json(artifacts / "result.json", result)
    print(f"NET-FETCH-922: {result['verdict']} control={int(args.gmac_off)} "
          f"vm={(result.get('vm') or {}).get('label', 'vm-unmeasured')} {su_token(result)} "
          f"{ie_home_token(result)} sheepssl={sheepssl_mode} artifacts={artifacts}",
          flush=True)
    return 0 if result["verdict"] == "PASS" else 1 if result["verdict"] == "FAIL" else 4


def main(argv: list[str] | None = None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--system", type=Path, required=True, help="pristine installed 9.2.2 disk")
    ap.add_argument("--browser-path", default="untitled/Applications (Mac OS 9)/Internet Explorer 5",
                    help="Finder folder components, slash-separated, containing IE5")
    ethernet = ap.add_mutually_exclusive_group()
    ethernet.add_argument("--ether-pci-pef", type=Path, help="research #2853 guest PCI Ethernet driver")
    ethernet.add_argument("--gmac-off", action="store_true", help="NS_NW_GMAC=0 negative control")
    ap.add_argument("--coherent-vmon", action="store_true",
                    help="pin explicit NS_M18_GUEST_VM_OFF=0 (Coherent VM-on, #2871); the "
                         "default arm already follows the #3451 scoped default")
    ap.add_argument("--slot", type=int, default=6, choices=range(8))
    ap.add_argument("--guest-su-schedule", choices=SU_MODES, default="off",
                    help="clear the private clone's Software Update schedule (default) or boot it "
                         "as installed (#3011, #3473)")
    ap.add_argument("--ie-home-page", choices=IE_HOME_MODES, default="blank",
                    help="set the private clone's IE home page to about:blank (default) or boot "
                         "it as installed, which stops at IE's startup Error (#3608)")
    ap.add_argument("--sheepssl", choices=("off", "on"), default="off",
                    help="pin NS_SHEEPSSL=0 by default to isolate plain HTTP over GMAC/slirp, or "
                         "opt into NS_SHEEPSSL=1 with a private NS_SHEEPSSL_DIR (#3757)")
    ap.add_argument("--artifact-dir", type=Path, default=HERE / "artifacts" /
                    time.strftime("net-fetch-922-%Y%m%d-%H%M%S"))
    native_nvram.add_argument(ap)
    raw_argv = list(sys.argv[1:] if argv is None else argv)
    args = ap.parse_args(raw_argv)
    if args.native_nvram == "on" and not native_nvram.wrapped():
        # Re-run the entire lane under the production creator: its lease and
        # typed descriptor stay owned until the guest and all scoring finish.
        if args.artifact_dir.exists():
            ap.error(f"artifact dir exists: {args.artifact_dir}")
        try:
            code = native_nvram.wrap([*raw_argv, "--artifact-dir", str(args.artifact_dir.resolve())],
                                     Path(__file__).resolve(),
                                     args.artifact_dir.resolve() / "native-nvram")
        except native_nvram.Unavailable as exc:
            print(f"NET-FETCH-922: UNMEASURED {exc}", flush=True)
            return 4
        if native_nvram.refused(code):
            print("NET-FETCH-922: UNMEASURED native NVRAM creator refused", flush=True)
            return 4
        return code
    return run(args)


if __name__ == "__main__":
    sys.exit(main())
