#!/usr/bin/env python3
"""Packaged removable ATA lifecycle across authentic Restart (#525/#956)."""
from __future__ import annotations

import argparse
import contextlib
import hashlib
import json
import os
import signal
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any

from sse2e.library_manifest import read_manifest

from sse2e import fast_path, native_nvram, session, siliconsheep, uidump
from sse2e import vnc as vnc_driver
from sse2e.console_frame import RpcConsole
from sse2e.session import powerdown_ack_count, reset_ack_count

import run_newworld
import run_siliconsheep_import as imported
import run_siliconsheep_install as installer
import run_siliconsheep_optical as optical
import run_siliconsheep_shared_folder as shared_gate

TOOLS_DIR = Path(__file__).resolve().parents[1] / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
from sheeplib import media  # noqa: E402

NATIVE_HFSPLUS = TOOLS_DIR / "native-hfsplus.py"
HOST_MOUNT_METADATA = frozenset({".fseventsd"})
NATIVE_HFSPLUS_KINDS = frozenset({"apm-hfsplus-ata", "apm-hfsplus-data"})


SOURCE_NAME = "host525.txt"
GUEST_VOLUME_METADATA = {
    "Desktop DB",
    "Desktop DF",
    "Desktop Folder",
    "TheVolumeSettingsFolder",
    "Trash",
}
SOURCE_BYTES = (
    b"NewSheep managed Exchange Disk proof 525\r"
    + b"Finder must create the exported copy before authentic Restart.\r" * 64
)


def create_import_source(work: Path, host_source: Path) -> Path:
    """Create external ATA/APM HFS input; this fixture is never the runtime backend."""
    tools = {name: shutil.which(name) for name in ("hformat", "hmount", "hcopy", "humount")}
    missing = [name for name, path in tools.items() if path is None]
    if missing:
        raise siliconsheep.AcceptanceError(
            f"imported-removable E2E requires hfsutils ({', '.join(missing)} missing)"
        )
    bare = work / "portable-work.hfs"
    wrapped = work / "portable-work.dsk"
    bare.write_bytes(b"")
    with bare.open("r+b") as handle:
        handle.truncate(64 * 1024 * 1024)
    formatted = subprocess.run(
        [str(tools["hformat"]), "-f", "-l", "Portable Work", str(bare)],
        text=True, capture_output=True,
    )
    if formatted.returncode != 0:
        raise siliconsheep.AcceptanceError(
            f"could not format removable fixture: {formatted.stdout}{formatted.stderr}"
        )
    with bare.open("r+b") as handle:
        handle.write(b"LK")
    hfs_home = work / "hfs-source"
    hfs_home.mkdir()
    env = {**os.environ, "HOME": str(hfs_home)}
    mounted = subprocess.run(
        [str(tools["hmount"]), str(bare)], env=env, text=True, capture_output=True,
    )
    if mounted.returncode != 0:
        raise siliconsheep.AcceptanceError(
            f"could not mount removable fixture: {mounted.stdout}{mounted.stderr}"
        )
    try:
        copied = subprocess.run(
            # Raw mode preserves the data fork byte-for-byte. MacBinary mode
            # would interpret the host fixture as an encoded container and
            # make this test about hfsutils conversion rather than our import.
            [str(tools["hcopy"]), "-r", str(host_source), f":{SOURCE_NAME}"],
            env=env, text=True, capture_output=True,
        )
        if copied.returncode != 0:
            raise siliconsheep.AcceptanceError(
                f"could not seed removable fixture: {copied.stdout}{copied.stderr}"
            )
    finally:
        subprocess.run([str(tools["humount"])], env=env, text=True, capture_output=True)
    sheep = Path(__file__).resolve().parents[1] / "tools" / "sheep"
    result = subprocess.run(
        [str(sheep), "media", "wrap", str(bare), "--output", str(wrapped), "--writable"],
        text=True, capture_output=True,
    )
    if result.returncode != 0:
        raise siliconsheep.AcceptanceError(
            f"could not wrap removable fixture: {result.stdout}{result.stderr}"
        )
    return wrapped


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def successful_removable_eject(log_text: str) -> bool:
    """Require final medium absence and a completed, not merely attempted, eject."""
    for line in log_text.splitlines():
        if not line.startswith("[ATA] ") or "removable=1" not in line:
            continue
        fields = dict(
            token.split("=", 1) for token in line.split()
            if "=" in token
        )
        if fields.get("media") == "0" and int(fields.get("eject", "0")) > 0:
            return True
    return False


@contextlib.contextmanager
def _native_hfsplus_mount(disk: Path, state_dir: Path, *, label: str):
    """Attach an HFS+ disk privately via `native-hfsplus.py` and yield `<state_dir>/volume`."""
    shutil.rmtree(state_dir, ignore_errors=True)
    state_dir.mkdir(parents=True, exist_ok=True)
    state_file = state_dir / "mount.json"
    volume_dir = state_dir / "volume"
    mounted = subprocess.run(
        [
            sys.executable, str(NATIVE_HFSPLUS),
            "attach", "--image", str(disk), "--state", str(state_file),
        ],
        text=True, capture_output=True,
    )
    if mounted.returncode != 0:
        if not state_file.exists():
            shutil.rmtree(state_dir, ignore_errors=True)
        raise siliconsheep.AcceptanceError(
            f"could not inspect {label}: {mounted.stdout}{mounted.stderr}"
        )
    body_error: BaseException | None = None
    try:
        yield volume_dir
    except BaseException as exc:
        body_error = exc
        raise
    finally:
        detached = subprocess.run(
            [sys.executable, str(NATIVE_HFSPLUS), "detach", "--state", str(state_file)],
            text=True, capture_output=True,
        )
        if detached.returncode != 0:
            # Keep `mount.json` intact when detach fails so recovery identity is never dropped.
            if body_error is None:
                raise siliconsheep.AcceptanceError(
                    f"could not detach {label}: {detached.stdout}{detached.stderr}"
                )
        else:
            shutil.rmtree(state_dir, ignore_errors=True)


@contextlib.contextmanager
def _hfsutils_mount(disk: Path, state_dir: Path, *, label: str, missing_error: str):
    """Attach a legacy Classic HFS removable import image via hfsutils."""
    tools = {name: shutil.which(name) for name in ("hmount", "hls", "hcopy", "humount")}
    missing = [name for name, path in tools.items() if path is None]
    if missing:
        raise siliconsheep.AcceptanceError(f"{missing_error} ({', '.join(missing)} missing)")
    shutil.rmtree(state_dir, ignore_errors=True)
    state_dir.mkdir(parents=True, exist_ok=True)
    env = {**os.environ, "HOME": str(state_dir)}
    mounted = subprocess.run(
        [str(tools["hmount"]), str(disk), "1"], env=env,
        text=True, capture_output=True,
    )
    if mounted.returncode != 0:
        shutil.rmtree(state_dir, ignore_errors=True)
        raise siliconsheep.AcceptanceError(
            f"could not inspect {label}: {mounted.stdout}{mounted.stderr}"
        )
    try:
        yield tools, env
    finally:
        subprocess.run(
            [str(tools["humount"])], env=env, text=True, capture_output=True,
        )
        shutil.rmtree(state_dir, ignore_errors=True)


def _is_native_hfsplus_image(disk: Path) -> bool:
    try:
        return media.inspect(disk).kind in NATIVE_HFSPLUS_KINDS
    except media.MediaError as exc:
        raise siliconsheep.AcceptanceError(
            f"could not inspect stopped Exchange Disk: {exc}"
        ) from exc


def hfs_root_names(disk: Path, state_dir: Path) -> set[str]:
    """List the stopped disk without modifying it; never call while a guest owns the image."""
    if _is_native_hfsplus_image(disk):
        with _native_hfsplus_mount(disk, state_dir, label="stopped Exchange Disk") as volume_dir:
            return {
                entry.name for entry in volume_dir.iterdir()
                if entry.name not in HOST_MOUNT_METADATA
            }
    with _hfsutils_mount(
        disk, state_dir,
        label="stopped Exchange Disk",
        missing_error="removable-media E2E requires hfsutils",
    ) as (tools, env):
        listed = subprocess.run(
            [str(tools["hls"]), "-1a"], env=env, text=True, capture_output=True,
        )
        if listed.returncode != 0:
            raise siliconsheep.AcceptanceError(
                f"could not list stopped Exchange Disk: {listed.stdout}{listed.stderr}"
            )
        return {
            line.rstrip("\r\n") for line in listed.stdout.splitlines()
            if line.rstrip("\r\n") not in {"", ".", ".."}
        }


def hfs_read_file(disk: Path, guest_name: str, state_dir: Path) -> bytes:
    """Read one stopped-disk data fork without giving host and guest joint ownership."""
    if not guest_name or "/" in guest_name or "\\" in guest_name or guest_name in {".", ".."}:
        raise siliconsheep.AcceptanceError(f"invalid root filename {guest_name!r}")
    if _is_native_hfsplus_image(disk):
        with _native_hfsplus_mount(disk, state_dir, label="stopped removable disk") as volume_dir:
            target = volume_dir / guest_name
            if target.is_symlink() or not target.is_file():
                raise siliconsheep.AcceptanceError(
                    f"could not read {guest_name!r} from stopped removable disk: not a regular file"
                )
            return target.read_bytes()
    with _hfsutils_mount(
        disk, state_dir,
        label="stopped removable disk",
        missing_error="removable-media E2E requires hfsutils",
    ) as (tools, env):
        output = state_dir / "data-fork.bin"
        copied = subprocess.run(
            [str(tools["hcopy"]), "-r", f":{guest_name}", str(output)],
            env=env, text=True, capture_output=True,
        )
        if copied.returncode != 0:
            raise siliconsheep.AcceptanceError(
                f"could not read {guest_name!r} from stopped removable disk: "
                f"{copied.stdout}{copied.stderr}"
            )
        return output.read_bytes()


class BootAdmissionTimeout(siliconsheep.AcceptanceError):
    """Packaged launch failed host boot admission before publishing a boot log."""


def _admission_timeout_detail(reader: Any, proc: subprocess.Popen[str]) -> str | None:
    rc = proc.poll()
    if rc is not None:
        thread = getattr(reader, "thread", None)
        if thread is not None and callable(getattr(thread, "is_alive", None)) and thread.is_alive():
            thread.join(timeout=1.0)
    events = siliconsheep.parse_events(reader.text())
    for event in reversed(events):
        if event.get("event") == "stopped" and (
            event.get("admissionTimedOut") is True or event.get("code") == 76
        ):
            return (
                f"admissionTimedOut={event.get('admissionTimedOut')!r}, "
                f"code={event.get('code')!r}"
            )
    if rc == 76:
        return "process exited 76"
    return None


def qualification_console(adapter: siliconsheep.PackagedAcceptance, text: str) -> RpcConsole:
    """No fallback to another launch or to a guessed port on SDL3."""
    endpoint = installer.packaged_rpc_socket(text)
    if adapter.console_owner_pid != os.getpid() or endpoint is None:
        raise siliconsheep.AcceptanceError(
            "qualification requires an owned SDL3 launch with one RPC endpoint"
        )
    return installer.packaged_console(endpoint)


def launch_to_finder(
    adapter: siliconsheep.PackagedAcceptance,
    vm_id: str,
    vm_home: Path,
    ui: Path,
    previous_log: Path | None,
    declared_vnc_port: int | None,
    boot_log_timeout: float = installer.PACKAGED_BOOT_LOG_TIMEOUT_SECONDS,
) -> tuple[subprocess.Popen[str], run_newworld.OutputReader, Path, Any]:
    proc = adapter.launch(vm_id, {
        **siliconsheep.STARTUP_MEMORY_ALERT_OVERLAY, "NS_INPUT_LOCKOUT": "1",
        "NS_UI_DUMP_DIR": str(ui), "NS_UI_FOREGROUND_SNAPSHOT": "1",
    })
    installer.ACTIVE_LAUNCHES.append((proc, vm_home))
    reader = run_newworld.OutputReader(proc)
    log = (
        installer.wait_for_new_packaged_boot_log(
            vm_home, previous_log, proc, timeout=max(60.0, boot_log_timeout),
            expected_generation=1,
        )
        if previous_log is not None
        else installer.wait_for_packaged_boot_log(
            vm_home, proc, timeout=boot_log_timeout)
    )
    if log is None:
        timeout_detail = _admission_timeout_detail(reader, proc)
        if timeout_detail is not None:
            raise BootAdmissionTimeout(
                "Exchange Disk boot admission timed out before publishing a boot log "
                f"({timeout_detail})"
            )
        raise siliconsheep.AcceptanceError("Exchange Disk boot did not publish a boot log")
    text, ready = run_newworld.wait_for_text(
        log, "[READY] desktop settled", 180.0, proc,
    )
    if ready is None or "[SYSV] osVersion=0x0922" not in text:
        raise siliconsheep.AcceptanceError(
            "Exchange Disk boot did not reach Mac OS 9.2.2 Finder"
        )
    if declared_vnc_port is None:
        return proc, reader, log, qualification_console(adapter, text)
    port = optical.vnc_port(vm_home)
    if session.resolve_console_transport() == "vnc":
        if port != declared_vnc_port:
            raise siliconsheep.AcceptanceError(
                f"packaged launch replaced isolated VNC port "
                f"{declared_vnc_port} with {port}"
            )
        if not run_newworld.wait_for_socket(port, 20.0):
            raise siliconsheep.AcceptanceError("Exchange Disk boot did not expose VNC")
    return proc, reader, log, session.open_console_for_log(log, legacy_port=port)


def wait_for_content_indexing(dump_dir: Path, proc, *, timeout: float = 180.0) -> None:
    """Wait for the source disk's real indexing task; do not close or counterfeit its result."""
    deadline = time.monotonic() + timeout
    quiet = 0
    observed = False
    last = None
    while time.monotonic() < deadline and proc.poll() is None:
        try:
            last = uidump.snapshot(dump_dir, timeout=3.0)
        except TimeoutError:
            quiet = 0
            time.sleep(0.5)
            continue
        indexing = last.find(title="Indexing Progress", visible=True)
        if indexing:
            # Find by Content can briefly yield to Finder/Control Strip and then reclaim the
            # front window. Three quiet observations prevent that yield from being mistaken for
            # completion; Command-W is deliberately avoided because it would cancel guest work.
            observed = True
            quiet = 0
        elif not observed:
            return
        else:
            quiet += 1
            if quiet >= 3:
                return
        time.sleep(1.0)
    detail = last.render() if last is not None else "no guest UI snapshot"
    raise siliconsheep.AcceptanceError(
        f"Mac OS content indexing did not finish within {timeout:.0f}s:\n{detail}"
    )


def qualify_imported_vm(
    adapter: siliconsheep.PackagedAcceptance,
    vm_id: str,
    vm_home: Path,
    ui: Path,
    declared_vnc_port: int | None,
    boot_log_timeout: float = installer.PACKAGED_BOOT_LOG_TIMEOUT_SECONDS,
    *, focus_desktop: bool = True,
) -> Path:
    # Direct callers (e.g. run_webview_variation.py) bypass main() while still invoking
    # launch_to_finder() (NS_UI_FOREGROUND_SNAPSHOT=1) and finder_focus_desktop().
    with uidump.foreground_snapshots():
        proc, _, log, vnc = launch_to_finder(
            adapter, vm_id, vm_home, ui, None, declared_vnc_port,
            boot_log_timeout,
        )
        try:
            # Import medium: it has no Setup Assistant startup item (see quit_first_boot_assistant).
            installer.quit_first_boot_assistant(vnc, ui, proc, log, required=False)
            optical.wait_for_installed(adapter, vm_id)
            wait_for_content_indexing(ui, proc)
            # File-transfer journeys need a closed Finder navigation surface. The Console resize
            # journey authenticates its own input baseline and must preserve the imported desktop.
            if focus_desktop:
                shared_gate.finder_focus_desktop(vnc, ui, proc)
            installer.stop_authentically(vm_home, proc)
            if powerdown_ack_count(log.read_text(errors="replace")) < 1:
                raise siliconsheep.AcceptanceError(
                    "qualification boot lacks authentic guest POWERDOWN evidence"
                )
            return log
        finally:
            if declared_vnc_port is None:
                vnc.close()


def main(argv: list[str] | None = None) -> int:
    # launch_to_finder() enables NS_UI_FOREGROUND_SNAPSHOT=1 and calls
    # shared_gate.finder_focus_desktop(), which requires qualified foreground-v1 ownership.
    with uidump.foreground_snapshots():
        return _main(argv)


def _main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--source", type=Path,
        default=Path(os.environ.get("NS_E2E_NEWWORLD_IMPORT", imported.DEFAULT_SOURCE)),
    )
    parser.add_argument("--work", type=Path)
    parser.add_argument("--existing-library", type=Path)
    parser.add_argument("--existing-vm-id")
    parser.add_argument(
        "--attachment", choices=("exchange", "imported"), default="exchange",
        help="generated Exchange Disk or externally sourced managed removable image",
    )
    parser.add_argument("--package-binary", type=Path, default=installer.PACKAGED_BINARY)
    parser.add_argument("--emulator", type=Path, default=installer.EMULATOR)
    args = parser.parse_args(argv)

    if bool(args.existing_library) != bool(args.existing_vm_id):
        raise siliconsheep.AcceptanceError(
            "--existing-library and --existing-vm-id must be supplied together"
        )
    source = args.source.expanduser().resolve()
    if not args.existing_library and not source.is_file():
        raise siliconsheep.AcceptanceError(
            f"installed 9.2.2 import source is absent: {source}; "
            "set NS_E2E_NEWWORLD_IMPORT"
        )

    work = args.work or Path(tempfile.mkdtemp(prefix="siliconsheep-exchange-e2e-"))
    work.mkdir(parents=True, exist_ok=True)
    artifacts = work / "artifacts"
    ui = work / "ui"
    imports = work / "imports"
    exports = work / "exports"
    source_exports = work / "source-exports"
    library = args.existing_library.resolve() if args.existing_library else work / "VMs"
    for path in (artifacts, ui, imports, exports, source_exports):
        path.mkdir(exist_ok=True)
    host_source = imports / SOURCE_NAME
    host_source.write_bytes(SOURCE_BYTES)
    attachment = args.attachment
    imported_media = attachment == "imported"
    volume_name = "NewSheep Exchange" if attachment == "exchange" else "Portable Work"
    import_source: Path | None = None
    source_removable_sha: str | None = None

    adapter = siliconsheep.PackagedAcceptance(
        args.package_binary, library, emulator=args.emulator,
    )
    if session.resolve_console_transport() != "vnc":
        adapter.console_owner_pid = os.getpid()
    qualification_log = None
    source_disk_sha = imported.sha256(source) if not args.existing_library else None
    if args.existing_library:
        vm_id = str(args.existing_vm_id)
        profiles = read_manifest(library)
        if len(profiles) != 1 or profiles[0].get("id") != vm_id:
            raise siliconsheep.AcceptanceError(
                "existing exchange run requires exactly the requested isolated VM"
            )
        if profiles[0].get("newworld_boot_role") != "installed":
            raise siliconsheep.AcceptanceError(
                "existing exchange run requires a verified installed NewWorld VM"
            )
    else:
        request = work / "create.json"
        imported.create_request(request, source)
        created = adapter.create(request)
        (artifacts / "created.json").write_text(json.dumps(created, indent=2) + "\n")
        vm_id = str(created["profile"]["id"])
        # Pin exchange-disk acceptance off so SheepSSL default-on stays scoped (#3757).
        adapter.set_sheepssl(vm_id, "off")

    vm_home = library / vm_id
    declared_vnc_port = optical.isolate_vnc_port(vm_home)
    exchange_path = vm_home / ("exchange.dsk" if attachment == "exchange" else "removable.dsk")
    profile_before = adapter.profile(vm_id)["profile"]
    if profile_before.get("exchange_disk") or exchange_path.exists():
        raise siliconsheep.AcceptanceError(
            "dedicated exchange gate requires a fresh isolated managed disk"
        )
    if not args.existing_library:
        qualification_log = qualify_imported_vm(
            adapter, vm_id, vm_home, ui, declared_vnc_port,
        )

    if attachment == "exchange":
        created_exchange = adapter.create_exchange(vm_id)["profile"]
        host_transfer = adapter.import_exchange(vm_id, host_source)["transfer"]
        import_plan = None
    else:
        import_source = create_import_source(work, host_source)
        source_removable_sha = sha256(import_source)
        import_plan = adapter.removable_import_plan(vm_id, import_source)["plan"]
        if (
            import_plan.get("volume") != volume_name
            or not import_plan.get("canCompleteSafely")
        ):
            raise siliconsheep.AcceptanceError(
                f"packaged removable import returned an unexpected plan: {import_plan}"
            )
        created_exchange = adapter.import_removable(vm_id, import_source)["profile"]
        host_transfer = None
    attached_path = Path(str(created_exchange.get("exchange_disk", ""))).resolve()
    if attached_path != exchange_path.resolve() or not exchange_path.is_file():
        raise siliconsheep.AcceptanceError(
            "packaged import/create did not attach the expected VM-owned disk"
        )
    if host_transfer is not None and (
        host_transfer.get("guestName") != SOURCE_NAME
        or host_transfer.get("bytes") != len(SOURCE_BYTES)
        or host_transfer.get("sha256") != sha256(host_source)
    ):
        raise siliconsheep.AcceptanceError(
            f"packaged file import returned an unexpected contract: {host_transfer}"
        )
    if imported_media and (
        created_exchange.get("exchange_disk_kind") != "imported-image"
        or not created_exchange.get("exchange_disk_import")
    ):
        raise siliconsheep.AcceptanceError(
            "packaged removable import omitted its imported-image provenance"
        )
    baseline_names = hfs_root_names(exchange_path, work / "hfs-baseline")
    if SOURCE_NAME not in baseline_names:
        raise siliconsheep.AcceptanceError(
            "stopped-disk verification did not find the imported host file"
        )

    previous_log = qualification_log
    if previous_log is None:
        try:
            previous_log = (vm_home / "last_run.log").resolve(strict=True)
        except OSError:
            pass
    proc, reader, first_log, vnc = launch_to_finder(
        adapter, vm_id, vm_home, ui, previous_log, declared_vnc_port,
    )
    if not args.existing_library:  # only a Mac this lane created; an existing library may predate #2759
        native = native_nvram.app_default_witness(adapter.profile(vm_id)["profile"],
                                                       first_log.read_text(errors="replace"))
        (artifacts / "native-nvram.json").write_text(json.dumps(native, indent=2) + "\n")
        if not native["ok"]:
            raise siliconsheep.AcceptanceError(native["reason"])
    wait_for_content_indexing(ui, proc)
    shared_gate.finder_focus_desktop(vnc, ui, proc)
    volume = installer.finder_open_and_wait(vnc, ui, proc, volume_name)
    (artifacts / "01-exchange-volume.txt").write_text(volume.render() + "\n")
    opened_source = installer.finder_open_and_wait(
        vnc, ui, proc, SOURCE_NAME, window_title=SOURCE_NAME,
    )
    (artifacts / "02-import-open.txt").write_text(opened_source.render() + "\n")
    vnc.capture(str(artifacts / "02-import-open.png"))
    vnc.key("super-q")
    time.sleep(3.0)

    # Quitting the document application reveals the already-open Exchange
    # Finder window.  Keep that measured window instead of closing it, returning
    # to the desktop, and depending on a second type-to-select of the disk icon.
    # The latter is timing-sensitive while Finder hands focus back from SimpleText.
    try:
        uidump.wait_for_window(ui, title=volume_name, timeout=10.0)
    except TimeoutError as error:
        raise siliconsheep.AcceptanceError(
            "Finder did not restore the open Exchange window after closing the imported file"
        ) from error
    vnc.type_text(SOURCE_NAME, delay=0.06)
    time.sleep(2.0)
    vnc.key("super-d")
    time.sleep(5.0)
    duplicate_view = uidump.snapshot(ui, timeout=10.0)
    (artifacts / "03-after-finder-duplicate.txt").write_text(
        duplicate_view.render() + "\n"
    )
    vnc.capture(str(artifacts / "03-after-finder-duplicate.png"))

    # Close the volume window, select the desktop icon by its real guest name,
    # and require Finder's Eject command before using it. This is the behavioral
    # consumer for the True-ATA removable identity; sending Command-E without
    # checking the menu could merely close/deselect an ordinary fixed disk.
    vnc.key("super-w")
    optical.wait_for_window_absent(ui, proc, volume_name)
    shared_gate.finder_focus_desktop(vnc, ui, proc)
    vnc.type_text(volume_name, delay=0.06)
    time.sleep(2.0)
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
            "Finder did not enable Eject for the selected Exchange Disk"
        )
    vnc.key("super-e")

    # Desktop icons are not represented by the guest UI dump, so do not infer
    # eject from a failed type-to-select. Once the icon is gone, typing its old
    # name can select and launch an unrelated desktop item (a measured run
    # opened QuickTime's registration alert). The real observable is the ATA
    # ledger checked after teardown: the guest must issue MEDIA EJECT, receive
    # success, and leave this removable device with no medium. Here a fresh
    # snapshot proves only that the guest observer remains live before Restart.
    try:
        eject_view = uidump.snapshot(ui, timeout=10.0)
    except TimeoutError as error:
        raise siliconsheep.AcceptanceError(
            "guest UI observer was not live after Exchange Disk Eject"
        ) from error
    if eject_view.find(title=volume_name, visible=True):
        raise siliconsheep.AcceptanceError(
            "Exchange Disk window reopened unexpectedly after guest Eject"
        )
    (artifacts / "04-after-guest-eject.txt").write_text(
        eject_view.render() + "\n"
    )
    vnc.capture(str(artifacts / "04-after-guest-eject.png"))

    # Use the established packaged-product Restart path: SIGHUP only asks the
    # emulator's idle hook to inject a real ADB Power key, wait for Mac OS's
    # actionable Shut Down/Restart dialog, and press its Restart key. Mac OS
    # still owns volume flush/unmount and emits the authoritative Cuda RESET;
    # the signal does not reset the CPU or manufacture a lifecycle result.
    os.kill(installer.managed_emulator_pid(vm_home), signal.SIGHUP)
    installer.await_restart(vm_home, proc, reader, None, 1, "exchange")
    restart_log = installer.wait_for_new_packaged_boot_log(
        vm_home, first_log, proc, timeout=120.0, expected_generation=2,
    )
    if restart_log is None:
        events = siliconsheep.parse_events(reader.text())
        raise siliconsheep.AcceptanceError(
            "Restart did not publish a distinct boot log; "
            f"supervisor events={events[-4:]}"
        )
    restart_text, restart_ready = run_newworld.wait_for_text(
        restart_log, "[READY] desktop settled", 180.0, proc,
        expected_count=2,
    )
    if restart_ready is None or "[SYSV] osVersion=0x0922" not in installer.post_restart_slice(restart_text):
        raise siliconsheep.AcceptanceError(
            "restarted exchange guest did not return to 9.2.2 Finder"
        )
    restart_port = optical.vnc_port(vm_home)
    if session.resolve_console_transport() == "vnc" and restart_port != declared_vnc_port:
        raise siliconsheep.AcceptanceError(
            f"Restart replaced isolated VNC port "
            f"{declared_vnc_port} with {restart_port}"
        )
    # Eject removes only the medium for that emulator process. A cold relaunch
    # reattaches the configured image; opening the volume again proves both
    # halves rather than treating a retained product preference as reinsertion.
    restart_vnc = session.open_console_for_log(restart_log, legacy_port=restart_port)
    wait_for_content_indexing(ui, proc)
    shared_gate.finder_focus_desktop(restart_vnc, ui, proc)
    reopened = installer.finder_open_and_wait(restart_vnc, ui, proc, volume_name)
    (artifacts / "05-reinserted-volume.txt").write_text(reopened.render() + "\n")
    installer.stop_authentically(vm_home, proc)

    first_final = first_log.read_text(errors="replace")
    restart_final = restart_log.read_text(errors="replace")
    if reset_ack_count(first_final) < 1:
        raise siliconsheep.AcceptanceError(
            "first exchange boot lacks authentic guest RESET evidence"
        )
    if powerdown_ack_count(restart_final) < 1:
        raise siliconsheep.AcceptanceError(
            "restarted exchange boot lacks authentic guest POWERDOWN evidence"
        )
    if not successful_removable_eject(first_final):
        raise siliconsheep.AcceptanceError(
            "guest eject did not complete with the removable ATA medium absent"
        )

    final_names = hfs_root_names(exchange_path, work / "hfs-final")
    # The first real Mac OS mount creates its normal desktop/settings/trash
    # structures on a freshly formatted HFS+ volume. They are guest-owned volume
    # metadata, not additional transferred user files. Require exactly one new
    # root entry after excluding only this explicit, measured set.
    guest_names = sorted(final_names - baseline_names - GUEST_VOLUME_METADATA)
    if len(guest_names) != 1:
        raise siliconsheep.AcceptanceError(
            f"Finder Duplicate produced {len(guest_names)} new root files: {guest_names}"
        )
    guest_name = guest_names[0]
    expected_sha = sha256(host_source)
    if imported_media:
        # Imported images are arbitrary user media, so the Exchange Disk's
        # offline host-file API intentionally refuses them. Inspect only after
        # authentic shutdown to prove the guest-read and guest-write journey
        # without weakening that ownership boundary for the sake of this gate.
        source_bytes = hfs_read_file(
            exchange_path, SOURCE_NAME, work / "hfs-read-source",
        )
        guest_bytes = hfs_read_file(
            exchange_path, guest_name, work / "hfs-read-guest",
        )
        if source_bytes != SOURCE_BYTES or guest_bytes != SOURCE_BYTES:
            raise siliconsheep.AcceptanceError(
                "stopped imported media did not preserve exact source and guest-copy bytes"
            )
        guest_transfer = None
        source_transfer = None
    else:
        guest_transfer = adapter.export_exchange(vm_id, guest_name, exports)["transfer"]
        exported_guest = exports / guest_name
        source_transfer = adapter.export_exchange(
            vm_id, SOURCE_NAME, source_exports,
        )["transfer"]
        exported_source = source_exports / SOURCE_NAME
        if (
            exported_guest.read_bytes() != SOURCE_BYTES
            or guest_transfer.get("sha256") != expected_sha
            or exported_source.read_bytes() != SOURCE_BYTES
            or source_transfer.get("sha256") != expected_sha
        ):
            raise siliconsheep.AcceptanceError(
                "stopped-VM export did not preserve exact source and guest-copy bytes"
            )
    if source_disk_sha is not None and imported.sha256(source) != source_disk_sha:
        raise siliconsheep.AcceptanceError(
            "exchange lifecycle changed its imported source system disk"
        )
    if (
        import_source is not None
        and source_removable_sha is not None
        and sha256(import_source) != source_removable_sha
    ):
        raise siliconsheep.AcceptanceError(
            "runtime removable lifecycle changed the user-selected import source"
        )

    disk_sha_before_reconnect = imported.sha256(exchange_path)
    disconnected = adapter.disconnect_exchange(vm_id)["profile"]
    if disconnected.get("exchange_disk") is not None or not exchange_path.is_file():
        raise siliconsheep.AcceptanceError(
            "Disconnect did not retain the managed Exchange Disk"
        )
    reconnected = (
        adapter.reconnect_removable(vm_id)["profile"]
        if imported_media
        else adapter.create_exchange(vm_id)["profile"]
    )
    if (
        Path(str(reconnected.get("exchange_disk", ""))).resolve()
        != exchange_path.resolve()
        or imported.sha256(exchange_path) != disk_sha_before_reconnect
    ):
        raise siliconsheep.AcceptanceError(
            "Reconnect did not reuse the unchanged VM-owned removable disk"
        )

    evidence = {
        "schemaVersion": 1,
        "verdict": "PASS",
        "vmId": vm_id,
        "attachment": attachment,
        "removableDisk": str(exchange_path),
        "removableImportPlan": import_plan,
        "hostFileImport": host_transfer,
        "guestExport": guest_transfer,
        "sourceExport": source_transfer,
        "rootNamesBeforeGuest": sorted(baseline_names),
        "rootNamesAfterShutdown": sorted(final_names),
        "logs": {
            "qualification": str(qualification_log) if qualification_log else None,
            "first": str(first_log),
            "restart": str(restart_log),
        },
        "bootLogReceipts": {
            "qualification": (
                fast_path.receipts(
                    qualification_log.read_text(errors="replace") if qualification_log.exists() else "",
                    runner="siliconsheep-exchange-disk (qualification)")
                if qualification_log else None),
            "first": fast_path.receipts(
                first_log.read_text(errors="replace") if first_log.exists() else "",
                runner="siliconsheep-exchange-disk (first)"),
            "restart": fast_path.receipts(
                restart_log.read_text(errors="replace") if restart_log.exists() else "",
                runner="siliconsheep-exchange-disk (restart)"),
        },
        "lifecycle": {
            "createdOrImported": True,
            "sourceFileVisibleInFinder": True,
            "guestDuplicateCreated": True,
            "guestAtaEject": True,
            "authenticRestart": True,
            "removableReinsertedAfterRestart": True,
            "authenticPowerDown": True,
            "exactByteReadback": True,
            "disconnectedAndReused": True,
        },
        "claimBoundary": (
            "ATA/APM HFS images and ordinary root-level data forks only; no USB/Zip/floppy, "
            "resource-fork, Finder metadata, "
            "directory, Unicode-name, or simultaneous host/guest access claim"
        ),
        "noForge": (
            "The harness seeded only host525.txt before launch. It did not create, copy, "
            "rename, or rewrite the guest duplicate. Finder Duplicate ran while the guest "
            "exclusively owned the VM-owned disk; stopped-disk inspection or product export "
            "ran only after both emulator processes completed authentic shutdown."
        ),
    }
    (artifacts / "lifecycle.json").write_text(json.dumps(evidence, indent=2) + "\n")
    print(
        f"PASS: packaged {attachment} removable import/create/guest-write/Restart/"
        f"shutdown/readback lifecycle; artifacts={artifacts}"
    )
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except BootAdmissionTimeout as error:
        print(f"FATAL-HARNESS: UNMEASURED(boot-admission-timeout): {error}", flush=True)
        raise SystemExit(4)
    finally:
        installer.cleanup_active_launches()
        vnc_driver.shutdown()
