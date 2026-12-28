#!/usr/bin/env python3
"""Live acceptance gate: staged software actually LAUNCHES in the guest (Task 10).

Every other gate in this pipeline proves a property of the host side: that `sheep stage`
classifies and builds an image, that the catalogue resolves and downloads with a matching
checksum, that `sheep preflight` accepts the result. None of that proves the thing that
actually matters -- an application stripped of its resource fork mounts perfectly and is
dead. A `.sit` extracted with forks dropped produces a volume that looks identical to a
correct one right up until something tries to run what is on it.

So this gate does not stop at "the volume mounted". It resolves a real catalogue entry,
stages it exactly the way a user would (`sheep catalog resolve` -> `sheep stage`), boots
Mac OS 9.2.2 to a real Finder desktop, inserts the staged image through the same
`METHOD_OPTICAL_INSERT` RPC path SheepStation's UI uses, opens the volume, and then opens
the application inside it -- and only calls the run a PASS once the guest's own frontmost
process sustains a change away from Finder AND names exactly the staged application, i.e.
the STAGED application's own window or menu bar is now up, not merely something's. A
sustained frontmost change that names something else is a named failure, not a PASS and
not silently retried. It then quits the application, ejects the disc from inside the guest, and checks
whether the host's `runtime_optical_media` state clears on its own (the design's "guest-eject
follow"), reporting honestly if it does not.

Run from SheepShaver/e2e/:  .venv/bin/python run_software_stage.py   (or `make e2e-software-stage`)
Requires: a logged-in GUI session, the packaged SheepStation binary built, the 9.2.2 import
source disk (NS_E2E_NEWWORLD_IMPORT / imported.DEFAULT_SOURCE), and network access the first
time a catalogue entry is fetched (subsequent runs hit the content-addressed stage cache).
"""
from __future__ import annotations

import argparse
import json
import os
import signal
import subprocess
import tempfile
import time
from pathlib import Path

from sse2e import fast_path, finder, observe, rpc, session, uidump
from sse2e.vnc import Vnc
from sse2e import vnc as vnc_driver

import run_newworld
import run_siliconsheep_import as imported
import run_siliconsheep_install as installer
import run_siliconsheep_optical as optical_gate
from sse2e import phase_profile
from sse2e import native_nvram, siliconsheep


HERE = Path(__file__).resolve().parent
SHEEP = HERE.parent / "tools" / "sheep"

# EV Override Installer: a single-file Installer VISE stub (Internet Archive auto-fetch,
# checksum-verified by the catalogue). Chosen deliberately over a full game archive: its
# volume-root filename is plain ASCII (no trademark glyph, no folder-symbol prefix) so
# Finder type-to-select can address it over VNC without a Unicode keystroke, and launching
# it reliably raises a real Installer VISE dialog window -- strong, unambiguous evidence for
# "the application's own window ... appears", not just a frontmost-process flip.
DEFAULT_CATALOG_ID = "ev-override"
DEFAULT_VOLUME_NAME = "EVORIDE"
DEFAULT_APP_NAME = "EV Override Installer"


def _run_sheep_json(*args: str) -> dict:
    completed = subprocess.run([str(SHEEP), *args], text=True, capture_output=True)
    if completed.returncode != 0:
        raise siliconsheep.AcceptanceError(
            f"sheep {' '.join(args)} exited {completed.returncode}: "
            f"{(completed.stdout + completed.stderr).strip()}"
        )
    lines = [ln for ln in completed.stdout.splitlines() if ln.strip()]
    if not lines:
        raise siliconsheep.AcceptanceError(f"sheep {' '.join(args)} produced no output")
    try:
        return json.loads(lines[-1])
    except json.JSONDecodeError as exc:
        raise siliconsheep.AcceptanceError(
            f"sheep {' '.join(args)} did not print JSON on its last line: {lines[-1]!r}"
        ) from exc


def resolve_and_stage(entry_id: str, volume_name: str, cache_dir: Path) -> Path:
    """The real user path: catalogue entry -> resolve -> stage. No shortcut through the
    library internals -- this shells out to the exact CLI a user would run."""
    resolved = _run_sheep_json("catalog", "resolve", entry_id, "--cache-dir", str(cache_dir),
                               "--json")
    if resolved.get("kind") != "fetched":
        raise siliconsheep.AcceptanceError(
            f"catalogue entry {entry_id!r} is a link-out, not auto-fetchable: {resolved}")
    source = Path(resolved["path"])
    if not source.is_file():
        raise siliconsheep.AcceptanceError(f"catalogue resolve reported a missing file: {source}")
    staged = _run_sheep_json("stage", str(source), "--volume-name", volume_name,
                             "--cache-dir", str(cache_dir), "--json")
    if staged.get("volume") != volume_name:
        raise siliconsheep.AcceptanceError(
            f"staged volume name {staged.get('volume')!r} != requested {volume_name!r}")
    path = Path(staged["path"])
    if not path.is_file():
        raise siliconsheep.AcceptanceError(f"sheep stage reported a missing image: {path}")
    return path


def preflight_optical(staged: Path) -> None:
    """The exact gate `insert_runtime_optical_impl` runs before it will touch the emulator
    (design doc SS3.3). Refusing here means the real insert path would refuse it too --
    stop and report rather than proceed to a boot that cannot possibly succeed."""
    completed = subprocess.run([str(SHEEP), "preflight", "--optical", str(staged)],
                               text=True, capture_output=True)
    if completed.returncode != 0:
        raise siliconsheep.AcceptanceError(
            "sheep preflight --optical refused the staged image -- Task 6's classification "
            "did not reach the real insert path: "
            f"{(completed.stdout + completed.stderr).strip()}"
        )


def _new_app_events(boot_log: Path, offset: int) -> list[observe.AppEvent]:
    text = boot_log.read_text(errors="replace")[offset:]
    return [e for e in (observe.parse_app(line) for line in text.splitlines()) if e is not None]


def _frontmost(boot_log: Path, offset: int) -> observe.AppEvent | None:
    events = _new_app_events(boot_log, offset)
    return events[-1] if events else None


def is_finder_frontmost(boot_log: Path, offset: int) -> bool:
    event = _frontmost(boot_log, offset)
    return event is not None and event.app == "Finder" and not event.modal


def wait_for_finder_frontmost(boot_log: Path, offset: int, proc, timeout: float) -> bool:
    """Poll (checking at least once, even for timeout=0) for Finder to reclaim the menu bar."""
    deadline = time.monotonic() + timeout
    while True:
        if is_finder_frontmost(boot_log, offset):
            return True
        if proc.poll() is not None or time.monotonic() >= deadline:
            return is_finder_frontmost(boot_log, offset)
        time.sleep(0.3)


def wait_for_app_launch(boot_log: Path, offset: int, proc, app_name: str, timeout: float,
                        *, confirm_window: float = 4.0) -> str:
    """Poll for the guest's frontmost process leaving Finder and STAYING away -- the
    menu-bar-ownership signal the emulator itself emits on every switch
    (`[APP] frontApp=...`), independent of whether the launched application ever draws a
    titled window.

    A one-off `frontApp` change is not on its own trustworthy evidence: background
    extensions (Control Strip, Apple menu items, startup INITs) can transiently claim the
    front process for a moment even with Finder still visibly in charge -- observed live in
    this gate's own first run, where a spurious `Control Strip Extension` blip would have
    been misreported as the staged application launching. So a candidate is only accepted
    once Finder has NOT reclaimed the menu bar for `confirm_window` seconds afterward.

    A SUSTAINED candidate is then compared against `app_name` -- this is the acceptance
    criterion this whole gate exists for: proving the STAGED application launched, not
    merely that *something* took the front. A mismatch is not a timeout and is not
    silently accepted or retried away: it is reported immediately, naming both what
    launched and what was expected, because that is itself a genuinely interesting result
    (something else grabbed the front, or the app reports a process name that differs from
    its filename) that a caller must not be allowed to paper over.

    Returns `app_name` on a matching sustained launch. Raises `siliconsheep.AcceptanceError`
    on a sustained MISMATCHED launch. Returns "" on a plain timeout (nothing ever
    sustained) -- the caller may legitimately retry that case, since a dropped
    type-to-select keystroke looks identical to "nothing happened yet".
    """
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            return ""
        candidate = _frontmost(boot_log, offset)
        if candidate is not None and candidate.app and candidate.app != "Finder":
            confirm_offset = len(boot_log.read_text(errors="replace"))
            reverted = wait_for_finder_frontmost(boot_log, confirm_offset, proc, confirm_window)
            if not reverted:
                if candidate.app != app_name:
                    raise siliconsheep.AcceptanceError(
                        f"a sustained frontmost-process change was observed, but it was "
                        f"{candidate.app!r}, not the staged application {app_name!r} -- "
                        f"the wrong thing took the front (or the app reports a process "
                        f"name that differs from its filename). This is a named mismatch, "
                        f"not a timeout, and is not retried."
                    )
                return app_name
            # Finder reclaimed the menu bar within the window: a blip, not a launch.
            # Move the search window past it and keep looking for a sustained one.
            offset = confirm_offset
        time.sleep(0.3)
    return ""


def launch_app_and_wait(vnc: Vnc, boot_log: Path, ui: Path, volume: str, proc,
                        app_name: str, *, attempts: int = 4,
                        per_attempt_timeout: float = 20.0) -> str | None:
    """Type-to-select + Command-O the application, retrying a dropped selection.

    Deliberately does NOT wait for a uidump window titled after the app -- third-party
    software is under no obligation to title its window that way, and some (fullscreen
    games, some installers) may show no conventional titled window at all. The sustained,
    NAME-MATCHED frontmost-process transition (see `wait_for_app_launch`) is the one
    signal the acceptance criterion actually needs: "the STAGED application's own window
    or menu bar appears" is exactly what owning the menu bar under its own name means. A
    mismatch propagates out of this function unretried -- see `wait_for_app_launch`.
    """
    for attempt in range(attempts):
        if proc.poll() is not None:
            raise siliconsheep.AcceptanceError(
                f"emulator exited before {app_name!r} could be opened (attempt {attempt + 1})")
        # A previous attempt or transient APP event during typing cannot
        # witness this Open. Qualify against the staged volume on every retry.
        with uidump.foreground_snapshots():
            offset = finder.dispatch_open(
                None, app_name, vnc=vnc, dump_dir=ui, parent_title=volume,
                select_settle=uidump.FINDER_SELECT_SETTLE, alive=lambda: proc.poll() is None,
                cursor=lambda: len(boot_log.read_text(errors="replace")),
            )
        launched = wait_for_app_launch(boot_log, offset, proc, app_name, per_attempt_timeout)
        if launched:
            return launched
    return None


def return_to_finder(vnc: Vnc, dump_dir: Path, boot_log: Path, offset: int, proc,
                     timeout: float = 30.0) -> bool:
    """Quit the frontmost (staged) application and wait for Finder to reclaim the menu bar.

    Tries Command-Q first (the universal quit shortcut); if that has not moved control back
    to Finder after a few seconds, falls back to clicking any visible dialog item whose text
    mentions Quit -- Installer VISE stubs commonly gate their welcome screen on a button
    rather than accepting the keystroke.
    """
    deadline = time.monotonic() + timeout
    clicked_quit = False
    while time.monotonic() < deadline:
        if wait_for_finder_frontmost(boot_log, offset, proc, timeout=0.0):
            return True
        if proc.poll() is not None:
            return False
        vnc.key("super-q")
        time.sleep(2.0)
        if wait_for_finder_frontmost(boot_log, offset, proc, timeout=0.0):
            return True
        if not clicked_quit:
            try:
                snap = uidump.snapshot(dump_dir, timeout=3.0)
                front = snap.front_window()
                if front is not None:
                    quit_item = next(
                        (it for it in front.items if "quit" in (it.text or "").lower()), None)
                    if quit_item is not None and quit_item.enabled:
                        vnc.click(*quit_item.rect.center)
                        clicked_quit = True
            except TimeoutError:
                pass
        time.sleep(1.0)
    return wait_for_finder_frontmost(boot_log, offset, proc, timeout=0.0)


def best_effort_shutdown(vm_home: Path, proc, concerns: list[str]) -> None:
    """Prefer the authentic guest shutdown path; fall back to a scoped,
    lease-verified termination so a stuck quit/eject dialog from a third-party
    installer -- upstream of the app-launch proof this gate exists for --
    cannot turn an already-proven PASS into a crashed script. Never kills by
    name: only the exact lease-owned emulator PID, mirroring
    installer.cleanup_active_launches()'s own fallback.
    """
    try:
        emulator_pid = installer.managed_emulator_pid(vm_home)
    except siliconsheep.AcceptanceError as exc:
        concerns.append(f"could not identify the leased emulator PID to shut down: {exc}")
        emulator_pid = None
    if emulator_pid is not None:
        try:
            os.kill(emulator_pid, signal.SIGUSR1)
            proc.wait(timeout=30.0)
            return
        except (OSError, subprocess.TimeoutExpired):
            pass
    concerns.append(
        "authentic guest shutdown (Power-key/SIGUSR1) did not complete within 30s after "
        "the quit/eject sequence -- terminating the leased emulator PID directly instead"
    )
    if emulator_pid is not None:
        try:
            os.kill(emulator_pid, signal.SIGTERM)
            proc.wait(timeout=15.0)
        except (OSError, subprocess.TimeoutExpired):
            pass


def eject_and_host_follow(vnc: Vnc, dump_dir: Path, boot_log: Path, proc, app_name: str,
                          adapter, vm_id: str, artifacts: Path, optical_gate_module,
                          concerns: list[str]) -> None:
    """Quit the staged app, eject its volume from inside the guest, and check whether the
    host's own inserted-disc state clears on its own (design SS4.4 'guest-eject follow').

    Raises on anything that stops the sequence outright; the caller treats that as a
    concern, not a gate failure -- Step 4 already proved the acceptance criterion.
    """
    quit_offset = len(boot_log.read_text(errors="replace"))
    if not return_to_finder(vnc, dump_dir, boot_log, quit_offset, proc, timeout=30.0):
        concerns.append(
            f"could not quit {app_name!r} back to Finder within 30s; eject/host-follow "
            "steps were skipped"
        )
        return

    rpc_endpoint = rpc.socket_path_from_log(boot_log.read_text(errors="replace"))
    with rpc.RpcClient.connect(rpc_endpoint) as stats_client:
        stats_before = phase_profile.parse_stats(
            stats_client.invoke_get_string(rpc.METHOD_GET_STATS))
    ejects_before = int(stats_before.get("guest_ejects", "0"))

    # Close the folder window and select the desktop disc icon (same fixed slot
    # run_siliconsheep_optical.py measured for this identical VM-creation path).
    vnc.key("super-w")
    box = optical_gate_module.DISC_ICON_BOX
    vnc.click_when_converged((box[0] + box[2]) // 2, (box[1] + box[3]) // 2)
    eject_item = None
    for _ in range(10):
        try:
            eject_ready = uidump.snapshot(dump_dir, timeout=3.0)
            eject_item = uidump.find_menu_item(eject_ready, "Eject", menu="Special")
        except (TimeoutError, AssertionError):
            time.sleep(0.3)
            continue
        break
    if eject_item is None or not eject_item.enabled:
        concerns.append("Finder did not enable Eject after selecting the staged volume")
        return

    eject_offset = len(boot_log.read_text(errors="replace"))
    vnc.key("super-e")
    _, ejected_at = run_newworld.wait_for_text(
        boot_log, "[ATAPI-MEDIA] ejected", 20.0, proc,
        read_log=lambda: boot_log.read_text(errors="replace")[eject_offset:],
    )
    if ejected_at is None:
        concerns.append("emulator did not acknowledge the guest optical ejection")

    deadline = time.monotonic() + 15.0
    ejects_after = ejects_before
    while time.monotonic() < deadline:
        with rpc.RpcClient.connect(rpc_endpoint) as stats_client:
            stats_after = phase_profile.parse_stats(
                stats_client.invoke_get_string(rpc.METHOD_GET_STATS))
        ejects_after = int(stats_after.get("guest_ejects", "0"))
        if ejects_after > ejects_before:
            break
        time.sleep(0.5)
    if ejects_after <= ejects_before:
        concerns.append(
            "guest_ejects counter did not increment after the guest-side eject "
            f"(before={ejects_before} after={ejects_after})"
        )
    else:
        print(f"guest_ejects counter incremented {ejects_before} -> {ejects_after}")

    # Design SS4.4 ("guest-eject follow"): the host should clear runtime_optical_media
    # on its own, with no host action. Check for that BEFORE calling eject_optical()
    # ourselves, so a host action cannot be mistaken for an automatic release.
    auto_released = False
    deadline = time.monotonic() + 10.0
    while time.monotonic() < deadline:
        current = adapter.profile(vm_id)["profile"]
        if current.get("runtime_optical_media") is None:
            auto_released = True
            break
        time.sleep(0.5)
    (artifacts / "guest-eject-follow.json").write_text(json.dumps({
        "guestEjectsBefore": ejects_before, "guestEjectsAfter": ejects_after,
        "autoReleasedWithoutHostAction": auto_released,
    }, indent=2) + "\n")
    if not auto_released:
        concerns.append(
            "host's runtime_optical_media did NOT clear on its own after the guest eject "
            "(design doc SS4.4 'guest-eject follow' is not wired to an automatic release "
            "yet -- calling eject_optical() explicitly to finish the run); the emulator-side "
            "guest_ejects counter is live and correct, this gap is host-side (SheepStation) "
            "state reconciliation"
        )
        released = adapter.eject_optical(vm_id)
        if released["profile"].get("runtime_optical_media") is not None:
            concerns.append("explicit eject_optical RPC did not clear the host state either")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--catalog-id", default=DEFAULT_CATALOG_ID)
    parser.add_argument("--volume-name", default=DEFAULT_VOLUME_NAME)
    parser.add_argument("--app-name", default=DEFAULT_APP_NAME)
    parser.add_argument("--source", type=Path,
                        default=Path(os.environ.get(
                            "NS_E2E_NEWWORLD_IMPORT", imported.DEFAULT_SOURCE)))
    parser.add_argument("--work", type=Path)
    parser.add_argument("--package-binary", type=Path, default=installer.PACKAGED_BINARY)
    parser.add_argument("--emulator", type=Path, default=installer.EMULATOR)
    args = parser.parse_args(argv)

    source = args.source.expanduser().resolve()
    if not source.is_file():
        raise siliconsheep.AcceptanceError(
            f"installed 9.2.2 import source is absent: {source}; set NS_E2E_NEWWORLD_IMPORT")
    if not SHEEP.is_file():
        raise siliconsheep.AcceptanceError(f"sheep CLI missing: {SHEEP}")

    work = args.work or Path(tempfile.mkdtemp(prefix="software-stage-e2e-"))
    work.mkdir(parents=True, exist_ok=True)
    artifacts = work / "artifacts"
    ui = work / "ui"
    library = work / "VMs"
    stage_cache = work / "stage-cache"
    artifacts.mkdir(exist_ok=True)
    ui.mkdir(exist_ok=True)

    concerns: list[str] = []

    # --- Step 1: resolve + stage a real catalogue entry, preflight it ---------------
    staged = resolve_and_stage(args.catalog_id, args.volume_name, stage_cache)
    preflight_optical(staged)
    (artifacts / "staged.json").write_text(json.dumps({
        "catalogId": args.catalog_id, "path": str(staged), "volume": args.volume_name,
    }, indent=2) + "\n")
    print(f"staged catalogue entry {args.catalog_id!r} -> {staged} (preflight accepted)")

    # --- Step 2: boot Mac OS 9.2.2 to a real Finder desktop --------------------------
    adapter = siliconsheep.PackagedAcceptance(
        args.package_binary, library, emulator=args.emulator,
    )
    if session.resolve_console_transport() != "vnc":
        adapter.console_owner_pid = os.getpid()
    request = work / "create.json"
    imported.create_request(request, source)
    created = adapter.create(request)
    profile = created["profile"]
    vm_id = str(profile["id"])
    adapter.set_sheepssl(vm_id, "off")
    vm_home = library / vm_id
    declared_vnc_port = optical_gate.isolate_vnc_port(vm_home)
    (artifacts / "created.json").write_text(json.dumps(created, indent=2) + "\n")

    proc = adapter.launch(vm_id, {**siliconsheep.STARTUP_MEMORY_ALERT_OVERLAY,
                                  "NS_INPUT_LOCKOUT": "1", "NS_UI_DUMP_DIR": str(ui), "NS_UI_FOREGROUND_SNAPSHOT": "1"})
    installer.ACTIVE_LAUNCHES.append((proc, vm_home))
    boot_log = installer.wait_for_packaged_boot_log(vm_home, proc, timeout=45.0)
    if boot_log is None:
        raise siliconsheep.AcceptanceError("launch did not publish a boot log")
    text, ready = run_newworld.wait_for_text(
        boot_log, "[READY] desktop settled", 180.0, proc,
    )
    if ready is None or "[SYSV] osVersion=0x0922" not in text:
        raise siliconsheep.AcceptanceError("boot did not reach Mac OS 9.2.2 Finder")
    native = native_nvram.app_default_witness(adapter.profile(vm_id)["profile"],
                                                   boot_log.read_text(errors="replace"))
    (artifacts / "native-nvram.json").write_text(json.dumps(native, indent=2) + "\n")
    if not native["ok"]:
        raise siliconsheep.AcceptanceError(native["reason"])
    port = optical_gate.vnc_port(vm_home)
    if session.resolve_console_transport() == "vnc":
        if port != declared_vnc_port:
            raise siliconsheep.AcceptanceError(
                f"launch replaced isolated VNC port {declared_vnc_port} with {port}")
        if port <= 0 or not run_newworld.wait_for_socket(port, 20.0):
            raise siliconsheep.AcceptanceError("launch did not expose its VNC endpoint")
    vnc = session.open_console_for_log(boot_log, legacy_port=port)
    # Import medium: it has no Setup Assistant startup item (see quit_first_boot_assistant).
    installer.quit_first_boot_assistant(vnc, ui, proc, boot_log, required=False)
    print(f"booted Mac OS 9.2.2 to Finder; boot_log={boot_log}")

    # --- Step 3: insert the staged image, confirm the volume appears ----------------
    insert_offset = len(boot_log.read_text(errors="replace"))
    inserted = adapter.insert_optical(vm_id, staged)
    if inserted["profile"].get("runtime_optical_media") != str(staged):
        raise siliconsheep.AcceptanceError(
            "insert RPC succeeded without persisting the selected media")
    _, inserted_at = run_newworld.wait_for_text(
        boot_log, "[ATAPI-MEDIA] inserted", 20.0, proc,
        read_log=lambda: boot_log.read_text(errors="replace")[insert_offset:],
    )
    if inserted_at is None:
        raise siliconsheep.AcceptanceError(
            "emulator did not acknowledge the runtime optical insertion")

    volume_snap = installer.finder_open_and_wait(
        vnc, ui, proc, args.volume_name, window_title=args.volume_name,
    )
    vnc.capture(str(artifacts / "volume-mounted.png"))
    (artifacts / "volume-window.txt").write_text(volume_snap.render() + "\n")
    print(f"volume {args.volume_name!r} appeared on the desktop and opened in Finder")

    # --- Step 4: launch the application; the frontmost-process change IS the pass --
    launched = launch_app_and_wait(vnc, boot_log, ui, args.volume_name, proc, args.app_name)
    vnc.capture(str(artifacts / "app-launch.png"))
    try:
        launch_snap = uidump.snapshot(ui, timeout=10.0)
        (artifacts / "app-launch-ui.txt").write_text(launch_snap.render() + "\n")
    except TimeoutError:
        pass
    if not launched:
        raise siliconsheep.AcceptanceError(
            "the staged application never became the guest's frontmost process -- its "
            "resource fork most likely did not survive staging. See "
            f"{artifacts / 'app-launch.png'} and {artifacts / 'app-launch-ui.txt'}."
        )
    print(f"application {launched!r} became frontmost -- its own window/menu bar is up "
          f"(this IS the acceptance criterion)")

    # --- Step 5: quit the app, eject in the guest, watch the host's own state ------
    # Best-effort and never fatal: the acceptance criterion (Step 4) is already proven at
    # this point. A third-party installer's own quit/dialog quirks (out of this pipeline's
    # control) must not turn a genuine PASS into a script crash -- report a concern instead.
    try:
        eject_and_host_follow(vnc, ui, boot_log, proc, launched, adapter, vm_id,
                              artifacts, optical_gate, concerns)
    except Exception as exc:  # noqa: BLE001 -- deliberately broad, see comment above
        concerns.append(f"eject/host-follow steps raised and were abandoned: {exc}")

    best_effort_shutdown(vm_home, proc, concerns)

    evidence = {
        "catalogId": args.catalog_id,
        "staged": {"path": str(staged), "volume": args.volume_name},
        "boot_log": str(boot_log),
        "bootLogReceipts": fast_path.receipts(
            boot_log.read_text(errors="replace") if boot_log.exists() else "",
            runner="software-stage"),
        "lifecycle": {
            "volumeMounted": True,
            "applicationLaunched": launched,
        },
        "concerns": concerns,
    }
    (artifacts / "lifecycle.json").write_text(json.dumps(evidence, indent=2) + "\n")

    if concerns:
        print("DONE_WITH_CONCERNS:")
        for concern in concerns:
            print(f"  - {concern}")
        print(f"but the acceptance criterion PASSED: {args.app_name!r} launched "
              f"(frontApp={launched!r}); artifacts={artifacts}")
    else:
        print(f"PASS: staged software mounted and LAUNCHED in the guest "
              f"(frontApp={launched!r}); artifacts={artifacts}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    finally:
        installer.cleanup_active_launches()
        vnc_driver.shutdown()
