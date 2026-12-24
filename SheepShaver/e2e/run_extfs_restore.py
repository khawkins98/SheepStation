"""Exercise #170 from SheepShaver/e2e on the W3 fixture host.

    ../tools/ns-boot-lock.sh shared --purpose extfs-restore -- python3 run_extfs_restore.py

Both boots use disposable media. After a real restore, guest PBHDelete
must refuse an open Shared Folder file and succeed once its fork closes.
"""
from pathlib import Path
import tempfile
import time

from run_sheepstation_w3_qualification import CANONICAL_FIXTURE, PROFILE, rpc_save_snapshot
from sse2e import fast_path, native_nvram
from sse2e.disk_probe import GuestProbe
from sse2e.session import GuestSession, clone_disk


def wait_for(description, check, timeout=30):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if result := check():
            print(description, flush=True)
            return result
        time.sleep(0.5)
    raise RuntimeError(f"Timed out waiting for {description}")


def expect(reply, field, value):
    print(reply, flush=True)
    if reply.cannot_measure or reply.field(field) != str(value):
        raise RuntimeError(f"Expected {field}={value}, received {reply.body}")


def check_delete(probe, shared):
    probe.ping()
    # Both the drive and volume name must agree before the probe will issue
    # a trap. Drive 1 is the only ExtFS volume on this fixture.
    target = (1, "Unix:DELME.TXT")
    expect(probe.hold_fork(*target, "df"), "open_err", 0)
    try:
        expect(probe.delete_file(*target), "delete_err", -47)  # fBsyErr
        if (shared / "DELME.TXT").read_bytes() != b"delete me":
            raise RuntimeError("Busy file was modified")
    finally:
        expect(probe.release_fork("df"), "close_err", 0)
    expect(probe.delete_file(*target), "delete_err", 0)
    if (shared / "DELME.TXT").exists() or (shared / "KEEP.TXT").read_bytes() != b"keep me":
        raise RuntimeError("Wrong files remaining after PBHDelete")


def run(root):
    shared = root / "shared"
    shared.mkdir()
    (shared / "DELME.TXT").write_bytes(b"delete me")
    (shared / "KEEP.TXT").write_bytes(b"keep me")
    bundle = root / "snapshot"
    for leg in ("save", "restore"):
        disk = root / f"{leg}.dsk"
        env = {"NS_UI_AUTH": "1", "NS_SDL_HIDE_WINDOW": "1", "NS_EXTFS_SAVE_TRACE": "1"}
        source = CANONICAL_FIXTURE
        if leg == "restore":
            env["NS_M18_DISK_VOLUME_PROBE_DIR"] = str(root / "probe")
            source = bundle / "disks" / "ata0.img"
            env.update(NS_RESTORE_SNAPSHOT=str(bundle), NS_SNAPSHOT_RAM_MMAP="1")
        clone_disk(source, disk)
        disk.chmod(0o600)
        with GuestSession(
            disk, root / leg, profile=PROFILE, extra_env=env,
            native=native_nvram.launch_inputs("off"), foreground_qualified=True,
            emulator_args=("--extfs", str(shared)), console_transport="rpc",
        ) as guest:
            boot_log = guest.boot_log
            print(guest.boot_log, flush=True)
            if leg == "save":
                wait_for("Finder ready", lambda: "[READY]" in guest.log_text(), 180)
                wait_for("Shared Folder mounted", lambda: "[EXTFS-NEWWORLD] install mounted" in guest.log_text())
                time.sleep(5)
                client = guest.attach_rpc()
                reply = guest.action(lambda: rpc_save_snapshot(client.client, bundle))
                if not reply.get("ok"):
                    raise RuntimeError(f"Snapshot save failed: {reply}")
            else:
                wait_for("restore", lambda: "[SNAPSHOT-RESTORE] status=ok" in guest.log_text(), 120)
                time.sleep(5)
                probe = GuestProbe(root / "probe")
                guest.action(lambda: check_delete(probe, shared))
        print(fast_path.receipts(boot_log.read_text(errors="replace"),
                                 runner=f"extfs-restore-{leg}"))


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="extfs-restore-") as work:
        run(Path(work).resolve())
    print("PASS: PBHDelete refused an open file and deleted it after close on restore")
