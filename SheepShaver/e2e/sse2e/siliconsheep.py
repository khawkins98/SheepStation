"""Packaged SheepStation acceptance-CLI adapter (#475)."""
from __future__ import annotations

import json
import subprocess
from pathlib import Path
from typing import Any


# #2096: overlay for packaged launches of a 9.2.x System saved with Virtual Memory ON (or no VM
# record, whose default is ON). NewWorld's default VM-off StartVM stub makes Boot3 take its
# failed-VM path, which puts up "There is not enough Virtual Memory to continue booting with
# extensions enabled" and then "There is not enough memory to load all of your extensions". With
# nobody to click OK each waits ~2 minutes; measured 2026-10-02 they were the whole of the ~255 s
# "slow boot" on macos922-import-source.dsk. The emulator's existing, separately gated matcher
# (disk_repair_text.h ext_disabled_alert_is_confirmable) presses OK on exactly those two alerts.
# It is a harness acknowledgement, not a fix: a real user still sees both alerts until #1897's
# faithful VM-off route lands, and extensions stay disabled on these boots either way.
STARTUP_MEMORY_ALERT_OVERLAY = {"NS_M18_AUTO_OK_EXT_DIALOG": "1"}


class AcceptanceError(RuntimeError):
    pass


def create_import_request(path: Path, source: Path) -> None:
    """Write a SheepStation existing-disk import request JSON file."""
    path.write_text(json.dumps({
        "name": "Imported Mac OS 9.2.2 Packaged Acceptance",
        "romPath": "", "ramMb": 256, "osTarget": "macos922",
        "machineTarget": "newworld", "diskMode": "existing", "diskSizeGb": 0,
        "diskPath": "", "cdPath": "", "screen": "win/640/480",
        "targetDiskMode": "existing", "targetDiskSizeGb": 0,
        "targetDiskPath": str(source),
        "confirmedFullCopy": True,
    }, indent=2) + "\n")


create_request = create_import_request


def parse_events(text: str) -> list[dict[str, Any]]:
    """Return only complete JSON event lines; launcher diagnostics may share stdout."""
    events: list[dict[str, Any]] = []
    for line in text.splitlines():
        try:
            value = json.loads(line)
        except json.JSONDecodeError:
            continue
        if isinstance(value, dict) and isinstance(value.get("event"), str):
            events.append(value)
    return events


class PackagedAcceptance:
    # #29: when set (to the harness's own PID), `launch` asks a ui-test app to make this process
    # the engine's console owner, so RPC input and SHM frames are authorised for the harness.
    # Opt-in because non-ui-test builds refuse the flag.
    console_owner_pid: int | None = None

    def __init__(self, binary: Path, library: Path, *, emulator: Path):
        self.binary = binary.resolve()
        self.library = library.resolve()
        self.emulator = emulator.resolve()
        if not self.binary.is_file():
            raise AcceptanceError(f"packaged SheepStation binary missing: {self.binary}")
        if not self.emulator.is_file():
            raise AcceptanceError(f"SheepShaver binary missing: {self.emulator}")
        self.library.mkdir(parents=True, exist_ok=True)

    def command(self, action: str, *args: str) -> list[str]:
        return [
            str(self.binary), "--acceptance", action,
            "--library", str(self.library), *args,
        ]

    def environment(self) -> dict[str, str]:
        import os
        return {
            **os.environ,
            "NS_SLOT_BINARY": str(self.emulator),
            # Keep default-on SheepSSL CA state out of real ~/Library during acceptance runs.
            "NS_SHEEPSSL_DIR": os.environ.get("NS_SHEEPSSL_DIR") or str(self.library.parent / "sheepssl"),
        }

    def child_options(self) -> dict[str, Any]:
        return {}

    def one_shot(self, action: str, *args: str, timeout: float | None = None) -> dict[str, Any]:
        completed = subprocess.run(
            self.command(action, *args), env=self.environment(),
            text=True, capture_output=True, timeout=timeout, **self.child_options(),
        )
        events = parse_events(completed.stdout)
        if completed.returncode != 0 or not events:
            detail = completed.stdout + completed.stderr
            raise AcceptanceError(
                f"packaged acceptance {action} failed ({completed.returncode}): {detail.strip()}"
            )
        event = events[-1]
        if event["event"] == "error":
            raise AcceptanceError(str(event.get("detail", "unknown packaged acceptance error")))
        return event

    def create(self, request_path: Path, *, timeout: float | None = None) -> dict[str, Any]:
        if timeout is None:
            return self.one_shot("create", "--request", str(request_path))
        return self.one_shot("create", "--request", str(request_path), timeout=timeout)

    def profile(self, vm_id: str) -> dict[str, Any]:
        return self.one_shot("profile", "--id", vm_id)

    def set_system_architecture(self, vm_id: str, architecture: str) -> dict[str, Any]:
        """#2871: the Settings -> Advanced -> System architecture production seam."""
        return self.one_shot(
            "set-system-architecture", "--id", vm_id, "--architecture", architecture,
        )

    def revert_newclassic_snapshot(self, vm_id: str) -> dict[str, Any]:
        """#2871: Settings -> Advanced "Revert to before last New Classic session"."""
        return self.one_shot("revert-newclassic-snapshot", "--id", vm_id)

    def delete_newclassic_snapshot(self, vm_id: str) -> dict[str, Any]:
        """#2871: Settings -> Advanced "Delete Snapshot"."""
        return self.one_shot("delete-newclassic-snapshot", "--id", vm_id)

    def set_graphics_adapter(self, vm_id: str, adapter: str) -> dict[str, Any]:
        return self.one_shot(
            "set-graphics-adapter", "--id", vm_id, "--adapter", adapter,
        )

    def set_sheepssl(self, vm_id: str, choice: str) -> dict[str, Any]:
        """Pin this VM's `sheepssl` pref (auto|on|off) before launch (#3757)."""
        return self.one_shot("set-sheepssl", "--id", vm_id, "--choice", choice)

    def insert_guest_tools(self, vm_id: str) -> dict[str, Any]:
        """Insert the SheepStation Guest Tools disc into the live VM."""
        return self.one_shot("insert-guest-tools", "--id", vm_id)

    def import_plan(self, path: Path) -> dict[str, Any]:
        return self.one_shot("plan-import", "--path", str(path))

    def mark_installed(self, vm_id: str) -> dict[str, Any]:
        return self.one_shot("mark-installed", "--id", vm_id)

    def set_shared_folder(self, vm_id: str, path: Path) -> dict[str, Any]:
        return self.one_shot(
            "set-shared-folder", "--id", vm_id, "--path", str(path),
        )

    def disconnect_shared_folder(self, vm_id: str) -> dict[str, Any]:
        return self.one_shot("disconnect-shared-folder", "--id", vm_id)

    def backup_plan(self, vm_id: str) -> dict[str, Any]:
        return self.one_shot("plan-backup", "--id", vm_id)

    def backup(self, vm_id: str) -> dict[str, Any]:
        return self.one_shot("backup", "--id", vm_id)

    def backups(self, vm_id: str) -> dict[str, Any]:
        return self.one_shot("list-backups", "--id", vm_id)

    def restore(self, vm_id: str, backup_id: str) -> dict[str, Any]:
        return self.one_shot("restore", "--id", vm_id, "--backup-id", backup_id)

    def create_work_disk(self, vm_id: str, name: str, size_mb: int) -> dict[str, Any]:
        return self.one_shot(
            "create-work-disk", "--id", vm_id, "--name", name,
            "--size-mb", str(size_mb),
        )

    def create_exchange(self, vm_id: str) -> dict[str, Any]:
        return self.one_shot("create-exchange", "--id", vm_id)

    def removable_import_plan(self, vm_id: str, path: Path) -> dict[str, Any]:
        return self.one_shot(
            "plan-removable-import", "--id", vm_id, "--path", str(path),
        )

    def import_removable(self, vm_id: str, path: Path) -> dict[str, Any]:
        return self.one_shot(
            "import-removable", "--id", vm_id, "--path", str(path),
        )

    def reconnect_removable(self, vm_id: str) -> dict[str, Any]:
        return self.one_shot("reconnect-removable", "--id", vm_id)

    def disconnect_exchange(self, vm_id: str) -> dict[str, Any]:
        return self.one_shot("disconnect-exchange", "--id", vm_id)

    def import_exchange(self, vm_id: str, path: Path) -> dict[str, Any]:
        return self.one_shot(
            "import-exchange", "--id", vm_id, "--path", str(path),
        )

    def export_exchange(
        self, vm_id: str, guest_name: str, destination: Path,
    ) -> dict[str, Any]:
        return self.one_shot(
            "export-exchange", "--id", vm_id, "--guest-name", guest_name,
            "--destination", str(destination),
        )

    def insert_optical(self, vm_id: str, path: Path) -> dict[str, Any]:
        return self.one_shot("insert-optical", "--id", vm_id, "--path", str(path))

    def eject_optical(self, vm_id: str) -> dict[str, Any]:
        return self.one_shot("eject-optical", "--id", vm_id)

    def launch(self, vm_id: str, overlays: dict[str, str], *, launcher=None) -> subprocess.Popen[str]:
        args: list[str] = ["--id", vm_id]
        for key, value in sorted(overlays.items()):
            args.extend(["--env", f"{key}={value}"])
        if self.console_owner_pid is not None:
            args.extend(["--console-owner-pid", str(self.console_owner_pid)])
        return (launcher or subprocess.Popen)(
            self.command("launch", *args), env=self.environment(),
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, bufsize=1, **self.child_options(),
        )
