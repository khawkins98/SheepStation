#!/usr/bin/env python3
"""Packaged SheepStation managed NewWorld system-disk import lifecycle (#511)."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import signal
import tempfile
import time
from pathlib import Path

from sse2e import fast_path, native_nvram, siliconsheep

import run_newworld
import run_siliconsheep_install as installer


DEFAULT_SOURCE = Path("/Users/Shared/macemu/macos922-import-source.dsk")


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


create_request = siliconsheep.create_request


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", type=Path,
                        default=Path(os.environ.get("NS_E2E_NEWWORLD_IMPORT", DEFAULT_SOURCE)))
    parser.add_argument("--work", type=Path)
    parser.add_argument("--package-binary", type=Path, default=installer.PACKAGED_BINARY)
    parser.add_argument("--emulator", type=Path, default=installer.EMULATOR)
    args = parser.parse_args(argv)

    source = args.source.expanduser().resolve()
    if not source.is_file():
        raise siliconsheep.AcceptanceError(
            f"installed 9.2.2 import source is absent: {source}; set NS_E2E_NEWWORLD_IMPORT")
    work = args.work or Path(tempfile.mkdtemp(prefix="siliconsheep-import-e2e-"))
    work.mkdir(parents=True, exist_ok=True)
    artifacts = work / "artifacts"
    ui = work / "ui"
    library = work / "VMs"
    artifacts.mkdir(exist_ok=True)
    ui.mkdir(exist_ok=True)

    source_size = source.stat().st_size
    source_before = sha256(source)
    adapter = siliconsheep.PackagedAcceptance(
        args.package_binary, library, emulator=args.emulator,
    )
    plan = adapter.import_plan(source)
    (artifacts / "import-plan.json").write_text(json.dumps(plan, indent=2) + "\n")
    facts = plan["plan"]
    if not facts.get("canCompleteSafely") or facts.get("logicalBytes") != source_size:
        raise siliconsheep.AcceptanceError("packaged capacity plan did not authorize the exact source")

    request = work / "create.json"
    create_request(request, source)
    created = adapter.create(request)
    (artifacts / "created.json").write_text(json.dumps(created, indent=2) + "\n")
    profile = created["profile"]
    vm_id = str(profile["id"])
    # Pin non-networking acceptance lane off so SheepSSL default-on stays scoped (#3757).
    adapter.set_sheepssl(vm_id, "off")
    vm_home = library / vm_id
    managed = Path(profile["system_disk"]).resolve()
    provenance = profile.get("system_disk_import") or {}
    if not (
        profile.get("storage_topology") == "native-separate-v1"
        and profile.get("installer_media") is None
        and profile.get("newworld_boot_role") == "target-pending"
        and profile.get("disk_paths") == [str(managed)]
        and managed.parent == vm_home.resolve()
        and managed != source
        and provenance.get("source_sha256") == source_before
        and provenance.get("source_path") == str(source)
    ):
        raise siliconsheep.AcceptanceError("packaged import did not preserve managed ownership and provenance")
    if sha256(source) != source_before or source.stat().st_size != source_size:
        raise siliconsheep.AcceptanceError("import changed the original source disk")
    if sha256(managed) != source_before:
        raise siliconsheep.AcceptanceError("managed import does not match the source bytes")

    proc = adapter.launch(vm_id, {
        **siliconsheep.STARTUP_MEMORY_ALERT_OVERLAY, "NS_INPUT_LOCKOUT": "1", "NS_UI_DUMP_DIR": str(ui),
    })
    installer.ACTIVE_LAUNCHES.append((proc, vm_home))
    reader = run_newworld.OutputReader(proc)
    first_log = installer.wait_for_packaged_boot_log(vm_home, proc, timeout=45.0)
    if first_log is None:
        raise siliconsheep.AcceptanceError("managed import did not publish an authoritative boot log")
    first_text, ready = run_newworld.wait_for_text(
        first_log, "[READY] desktop settled", 180.0, proc,
    )
    if ready is None or "[SYSV] osVersion=0x0922" not in first_text:
        raise siliconsheep.AcceptanceError("managed import did not reach Mac OS 9.2.2 Finder")
    if "[ATAPI-SHARED]" in first_text or "NS_M18_ATAPI_IMAGE" in first_text:
        raise siliconsheep.AcceptanceError("managed import boot unexpectedly attached optical media")
    native = native_nvram.app_default_witness(adapter.profile(vm_id)["profile"],
                                                   first_log.read_text(errors="replace"))
    (artifacts / "native-nvram.json").write_text(json.dumps(native, indent=2) + "\n")
    if not native["ok"]:
        raise siliconsheep.AcceptanceError(native["reason"])
    deadline = time.monotonic() + 10.0
    while time.monotonic() < deadline:
        confirmed = adapter.profile(vm_id)["profile"]
        if confirmed.get("newworld_boot_role") == "installed":
            break
        time.sleep(0.2)
    else:
        raise siliconsheep.AcceptanceError("Finder reached READY but import was not committed")

    os.kill(installer.managed_emulator_pid(vm_home), signal.SIGHUP)
    installer.await_restart(vm_home, proc, reader, None, 1, "import")
    restart_log = installer.wait_for_new_packaged_boot_log(
        vm_home, first_log, proc, timeout=60.0, expected_generation=2,
    )
    if restart_log is None:
        raise siliconsheep.AcceptanceError("Restart did not publish a new authoritative boot log")
    restart_text, restart_ready = run_newworld.wait_for_text(
        restart_log, "[READY] desktop settled", 180.0, proc,
        expected_count=2,
    )
    if restart_ready is None or "[SYSV] osVersion=0x0922" not in installer.post_restart_slice(restart_text):
        raise siliconsheep.AcceptanceError("managed import did not return to Finder after Restart")
    installer.stop_authentically(vm_home, proc)
    first_final = first_log.read_text(errors="replace")
    restart_final = restart_log.read_text(errors="replace")
    if first_final.count("[CUDA] authentic guest RESET acknowledged") < 1:
        raise siliconsheep.AcceptanceError("first import boot lacks authentic RESET evidence")
    if restart_final.count("[CUDA] authentic guest POWERDOWN acknowledged") < 1:
        raise siliconsheep.AcceptanceError("restarted import lacks authentic POWERDOWN evidence")
    if sha256(source) != source_before or source.stat().st_size != source_size:
        raise siliconsheep.AcceptanceError("runtime writes escaped the managed copy into the source")

    evidence = {
        "source": {"path": str(source), "size": source_size, "sha256": source_before,
                   "unchangedAfterLifecycle": True},
        "managed": {"path": str(managed), "sha256AtImport": source_before,
                    "copyMethod": provenance.get("copy_method")},
        "profile": adapter.profile(vm_id)["profile"],
        "logs": {"first": str(first_log), "restart": str(restart_log)},
        "bootLogReceipts": {
            "first": fast_path.receipts(first_final, runner="siliconsheep-import (first)"),
            "restart": fast_path.receipts(restart_final, runner="siliconsheep-import (restart)"),
        },
        "lifecycle": {"finder922": True, "restart": True, "powerdown": True,
                      "opticalAttached": False},
    }
    (artifacts / "lifecycle.json").write_text(json.dumps(evidence, indent=2) + "\n")
    print(f"PASS: packaged managed import booted, restarted, and powered down without changing its source; artifacts={artifacts}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    finally:
        installer.cleanup_active_launches()
