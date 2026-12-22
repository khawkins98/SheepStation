#!/usr/bin/env python3
"""Packaged SheepStation runtime optical insert/eject lifecycle (#513)."""
from __future__ import annotations

import argparse
import json
import os
import re
import socket
import tempfile
import time
from pathlib import Path

from sse2e import fast_path, imagecmp, native_nvram, session, siliconsheep, uidump
from sse2e.vnc import Vnc
from sse2e import vnc as vnc_driver

import run_newworld
import run_siliconsheep_import as imported
import run_siliconsheep_install as installer


# The optical icon's exact desktop slot. Keep the hard-disk icon above it out
# of this observable: Finder selection highlighting there is unrelated noise.
DISC_ICON_BOX = (570, 75, 615, 145)


def vnc_port(vm_home: Path) -> int:
    prefs = (vm_home / "prefs").read_text(errors="replace")
    return int(next((line.split()[1] for line in prefs.splitlines()
                     if line.startswith("vncport ")), "0"))


def isolate_vnc_port(vm_home: Path) -> int:
    """Keep this packaged lane independent of other agents' active VNC gates."""
    with socket.socket(socket.AF_INET6) as probe6, socket.socket() as probe4:
        probe6.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 1)
        probe6.bind(("::", 0))
        port = probe6.getsockname()[1]
        probe4.bind(("0.0.0.0", port))
    prefs_path = vm_home / "prefs"
    lines = [line for line in prefs_path.read_text().splitlines()
             if not line.startswith("vncport ")]
    prefs_path.write_text("\n".join([*lines, f"vncport {port}"]) + "\n")
    return port


def wait_for_window_absent(dump_dir: Path, proc, title: str, timeout: float = 20.0):
    # Two consecutive non-empty snapshots without the window (uidump.wait_window_absent):
    # one snapshot that happened to miss it during a redraw is not a disposal witness.
    try:
        return uidump.wait_window_absent(dump_dir, title, alive=lambda: proc.poll() is None,
                                         timeout=timeout)
    except uidump.WindowAbsenceUnproven as error:
        detail = error.last.render() if error.last is not None else "no guest UI snapshot"
        raise siliconsheep.AcceptanceError(
            f"Finder kept the ejected volume {title!r} mounted:\n{detail}" + f"\n({error})"
        ) from error


def quit_installer(vnc: Vnc, dump_dir: Path, proc):
    vnc.key("super-q")
    return wait_for_window_absent(dump_dir, proc, "Install Macintosh Software")


def wait_for_desktop_region(vnc: Vnc, output: Path, baseline: Path,
                            *, changed: bool, timeout: float = 20.0) -> float:
    deadline = time.monotonic() + timeout
    last_distance = -1
    while time.monotonic() < deadline:
        # Keep the VNC cursor out of the measured icon box; otherwise selecting
        # the disc can look like retained media after Finder has removed it.
        vnc.move(450, 450, settle=1.0)
        vnc.capture(str(output))
        last_distance = imagecmp.region_rms(output, baseline, DISC_ICON_BOX)
        if (changed and last_distance >= 15.0) or (not changed and last_distance <= 5.0):
            return last_distance
        time.sleep(1.0)
    state = "change from" if changed else "return to"
    raise siliconsheep.AcceptanceError(
        f"desktop disc-icon region did not {state} the empty-drive baseline "
        f"(RMS pixel distance {last_distance:.2f})"
    )


def wait_for_installed(adapter: siliconsheep.PackagedAcceptance,
                       vm_id: str, timeout: float = 15.0) -> dict:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        profile = adapter.profile(vm_id)["profile"]
        if profile.get("newworld_boot_role") == "installed":
            return profile
        time.sleep(0.2)
    raise siliconsheep.AcceptanceError(
        "Finder reached READY but the imported system was not committed as installed"
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", type=Path,
                        default=Path(os.environ.get(
                            "NS_E2E_NEWWORLD_IMPORT", imported.DEFAULT_SOURCE)))
    parser.add_argument("--iso", type=Path)
    parser.add_argument("--work", type=Path)
    parser.add_argument("--package-binary", type=Path, default=installer.PACKAGED_BINARY)
    parser.add_argument("--emulator", type=Path, default=installer.EMULATOR)
    args = parser.parse_args(argv)

    source = args.source.expanduser().resolve()
    iso = args.iso.expanduser().resolve() if args.iso else installer.resolve_asset("iso-922")
    if not source.is_file():
        raise siliconsheep.AcceptanceError(
            f"installed 9.2.2 import source is absent: {source}; set NS_E2E_NEWWORLD_IMPORT")
    if not iso.is_file():
        raise siliconsheep.AcceptanceError(f"optical fixture is absent: {iso}")

    work = args.work or Path(tempfile.mkdtemp(prefix="siliconsheep-optical-e2e-"))
    work.mkdir(parents=True, exist_ok=True)
    artifacts = work / "artifacts"
    ui = work / "ui"
    library = work / "VMs"
    artifacts.mkdir(exist_ok=True)
    ui.mkdir(exist_ok=True)
    source_before = imported.sha256(source)
    iso_before = imported.sha256(iso)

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
    # Pin optical acceptance lane off so SheepSSL default-on stays scoped (#3757).
    adapter.set_sheepssl(vm_id, "off")
    vm_home = library / vm_id
    declared_vnc_port = isolate_vnc_port(vm_home)
    (artifacts / "created.json").write_text(json.dumps(created, indent=2) + "\n")

    def launch_and_reach_finder(label: str, previous_log: Path | None = None):
        proc = adapter.launch(vm_id, {
            **siliconsheep.STARTUP_MEMORY_ALERT_OVERLAY, "NS_INPUT_LOCKOUT": "1", "NS_UI_DUMP_DIR": str(ui), "NS_UI_FOREGROUND_SNAPSHOT": "1",
        })
        installer.ACTIVE_LAUNCHES.append((proc, vm_home))
        reader = run_newworld.OutputReader(proc)
        boot_log = (installer.wait_for_new_packaged_boot_log(
            vm_home, previous_log, proc, timeout=60.0
        ) if previous_log is not None else installer.wait_for_packaged_boot_log(
            vm_home, proc, timeout=45.0
        ))
        if boot_log is None:
            raise siliconsheep.AcceptanceError(f"{label} did not publish a boot log")
        text, ready = run_newworld.wait_for_text(
            boot_log, "[READY] desktop settled", 180.0, proc,
        )
        if ready is None or "[SYSV] osVersion=0x0922" not in text:
            raise siliconsheep.AcceptanceError(f"{label} did not reach Mac OS 9.2.2 Finder")
        port = vnc_port(vm_home)
        if session.resolve_console_transport() == "vnc":
            if port != declared_vnc_port:
                raise siliconsheep.AcceptanceError(
                    f"packaged launch replaced isolated VNC port {declared_vnc_port} with {port}"
                )
            if port <= 0 or not run_newworld.wait_for_socket(port, 20.0):
                raise siliconsheep.AcceptanceError(f"{label} did not expose its VNC endpoint")
        vnc = session.open_console_for_log(boot_log, legacy_port=port)
        # Import medium: it has no Setup Assistant startup item (see quit_first_boot_assistant).
        installer.quit_first_boot_assistant(vnc, ui, proc, boot_log, required=False)
        return proc, reader, boot_log, vnc

    first_proc, _first_reader, first_log, first_vnc = launch_and_reach_finder("empty-drive boot")
    native = native_nvram.app_default_witness(adapter.profile(vm_id)["profile"],
                                                   first_log.read_text(errors="replace"))
    (artifacts / "native-nvram.json").write_text(json.dumps(native, indent=2) + "\n")
    if not native["ok"]:
        raise siliconsheep.AcceptanceError(native["reason"])
    wait_for_installed(adapter, vm_id)
    empty_desktop = artifacts / "empty-drive.png"
    first_vnc.capture(str(empty_desktop))
    inserted = adapter.insert_optical(vm_id, iso)
    if inserted["profile"].get("runtime_optical_media") != str(iso):
        raise siliconsheep.AcceptanceError("insert RPC succeeded without persisting selected media")
    first_text, inserted_at = run_newworld.wait_for_text(
        first_log, "[ATAPI-MEDIA] inserted", 20.0, first_proc,
    )
    if inserted_at is None:
        raise siliconsheep.AcceptanceError("emulator did not acknowledge runtime optical insertion")
    mounted = installer.finder_open_and_wait(
        first_vnc, ui, first_proc, "Mac OS Install", window_title="Install Macintosh Software",
    )
    (artifacts / "runtime-insert-ui.txt").write_text(mounted.render() + "\n")
    first_vnc.capture(str(artifacts / "runtime-insert.png"))
    quit_installer(first_vnc, ui, first_proc)
    installer.stop_authentically(vm_home, first_proc)

    persisted = adapter.profile(vm_id)["profile"]
    if persisted.get("runtime_optical_media") != str(iso):
        raise siliconsheep.AcceptanceError("inserted media was not retained after Power Down")

    second_proc, _second_reader, second_log, second_vnc = launch_and_reach_finder(
        "persisted-disc boot", first_log
    )
    persisted_distance = wait_for_desktop_region(
        second_vnc, artifacts / "persisted-disc.png", empty_desktop, changed=True,
    )
    # Experiment: ask Mac OS to release the mounted volume through Finder before
    # the host closes its backing image. The guest owns the unmount and issues
    # START STOP UNIT; a host-side force-detach alone leaves Finder's volume live.
    second_vnc.key("super-w")
    wait_for_window_absent(ui, second_proc, "Mac OS 9.2.2")
    second_vnc.click_when_converged(590, 108)
    eject_item = None
    for _ in range(10):
        try:
            eject_ready = uidump.snapshot(ui, timeout=3.0)
            eject_item = uidump.find_menu_item(eject_ready, "Eject", menu="Special")
        except (TimeoutError, AssertionError):
            time.sleep(0.3)
            continue
        break
    if eject_item is None or not eject_item.enabled:
        raise siliconsheep.AcceptanceError(
            "Finder did not enable Eject after selecting the mounted optical volume"
        )
    second_vnc.key("super-e")
    # Finder owns mounted-volume teardown.  Do not race it with the host-side
    # reconciliation RPC: first prove that the guest removed the volume, then
    # clear SheepStation's retained backing-image selection.
    ejected_distance = wait_for_desktop_region(
        second_vnc, artifacts / "runtime-eject.png", empty_desktop, changed=False,
    )
    ejected = adapter.eject_optical(vm_id)
    if ejected["profile"].get("runtime_optical_media") is not None:
        raise siliconsheep.AcceptanceError("eject RPC succeeded without clearing selected media")
    second_text, ejected_at = run_newworld.wait_for_text(
        second_log, "[ATAPI-MEDIA] ejected", 20.0, second_proc,
    )
    if ejected_at is None:
        raise siliconsheep.AcceptanceError("emulator did not acknowledge runtime optical ejection")
    absent = uidump.snapshot(ui, timeout=5.0)
    (artifacts / "runtime-eject-ui.txt").write_text(absent.render() + "\n")
    installer.stop_authentically(vm_home, second_proc)

    second_final = second_log.read_text(errors="replace")
    atapi_stats = re.findall(r"\[ATAPI-SHARED\].*blocks_read=(\d+)", second_final)
    if not atapi_stats or int(atapi_stats[-1]) <= 0:
        raise siliconsheep.AcceptanceError(
            "persisted optical boot produced no guest ATAPI block reads"
        )

    if imported.sha256(source) != source_before or imported.sha256(iso) != iso_before:
        raise siliconsheep.AcceptanceError("read-only optical lifecycle changed a source fixture")
    final_profile = adapter.profile(vm_id)["profile"]
    if final_profile.get("runtime_optical_media") is not None:
        raise siliconsheep.AcceptanceError("ejected state did not persist after Power Down")

    evidence = {
        "source": {"path": str(source), "sha256": source_before, "unchanged": True},
        "optical": {"path": str(iso), "sha256": iso_before, "unchanged": True},
        "profile": final_profile,
        "logs": {"emptyDrive": str(first_log), "persistedDisc": str(second_log)},
        "bootLogReceipts": {
            "emptyDrive": fast_path.receipts(
                first_log.read_text(errors="replace") if first_log.exists() else "",
                runner="siliconsheep-optical (emptyDrive)"),
            "persistedDisc": fast_path.receipts(
                second_final, runner="siliconsheep-optical (persistedDisc)"),
        },
        "lifecycle": {
            "runtimeInsertMountedInGuest": True,
            "insertedStateSurvivedPowerDown": True,
            "persistedDiscMountedAfterStart": True,
            "runtimeEjectUnmountedInGuest": True,
            "ejectedStateSurvivedPowerDown": True,
            "persistedDesktopRegionDistance": persisted_distance,
            "ejectedDesktopRegionDistance": ejected_distance,
            "persistedGuestBlocksRead": int(atapi_stats[-1]),
        },
    }
    (artifacts / "lifecycle.json").write_text(json.dumps(evidence, indent=2) + "\n")
    print(f"PASS: packaged runtime optical insert/persist/eject lifecycle; artifacts={artifacts}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    finally:
        installer.cleanup_active_launches()
        vnc_driver.shutdown()
