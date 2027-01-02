"""Live #169 regression using private clones of an installed 9.2.2 system."""

import argparse
import hashlib
import json
import shutil
import tempfile
import time
from pathlib import Path

import machfs

from run_sheepstation_w3_qualification import PROFILE, rpc_save_snapshot
from run_newworld_922_coexistence import _assert_guest_write_stat
from sse2e import fast_path, disk_probe, native_nvram, rpc, volumes
from sse2e.session import GuestSession, clone_disk


def wait_for(guest, marker):
    deadline = time.monotonic() + 180
    while time.monotonic() < deadline:
        log = guest.log_text()
        if marker in log:
            return
        if "[SNAPSHOT-RESTORE] status=refused" in log:
            break
        time.sleep(0.5)
    raise RuntimeError(f"Missing {marker}: {log[-1500:]}")


def cycle(system, root, hot):
    work = root / "work.dsk"
    volume = machfs.Volume()
    volume.name = "Work Disk"
    work.write_bytes(volume.write(32 * 1024 * 1024, align=512))
    previous = None
    # The second resume exercises the mounted-state reader on restored memory.
    for leg in range(3):
        print(f"hot={hot} leg={leg}", flush=True)
        env = {"NS_M18_DISK_CLASSIC": "1", "NS_SDL_HIDE_WINDOW": "1", "NS_UI_AUTH": "1"}
        channel = root / f"probe-{leg}"
        channel.mkdir()
        env["NS_M18_DISK_VOLUME_PROBE_DIR"] = str(channel)
        if previous:
            system = previous / "disks/ata0.img"
            manifest = json.loads((previous / "manifest.json").read_text())
            tag = hashlib.sha256(work.name.encode()).hexdigest()
            paths = [d["path"] for d in manifest["disks"] if d["role"] == "hle_disk_0"]
            if paths != [f"disks/hle_disk_0-{tag}.img"]:
                raise RuntimeError(f"Wrong Work Disk provenance: {paths}")
            work = root / f"work-{leg}.dsk"
            shutil.copyfile(previous / paths[0], work)
            env.update(NS_RESTORE_SNAPSHOT=str(previous), NS_SNAPSHOT_RAM_MMAP="1")
        if previous or not hot:
            env["NS_M18_DISK_CLASSIC_IMAGE"] = str(work)
        disk = root / f"system-{leg}.dsk"
        clone_disk(system, disk)
        disk.chmod(0o600)
        with GuestSession(
            disk,
            root / f"ui-{leg}",
            profile=PROFILE,
            extra_env=env,
            native=native_nvram.launch_inputs("off"),
            foreground_qualified=True,
            console_transport="rpc",
        ) as guest:
            boot_log = guest.boot_log
            wait_for(guest, "[SNAPSHOT-RESTORE] status=ok" if previous else "[READY]")
            endpoint = rpc.socket_path_from_log(guest.log_text())
            with rpc.RpcClient.connect(endpoint, timeout=30) as client:
                deadline = time.monotonic() + 30
                while (
                    previous and not client.get_snapshot_status()["restore_completed"]
                ):
                    if time.monotonic() >= deadline:
                        raise RuntimeError("Restore incomplete")
                    time.sleep(0.5)
                # The MCP tools refuse a Mac while this is true.
                if client.get_snapshot_status()["restoring"]:
                    raise RuntimeError("Still restoring after the restore completed")
                if hot and not previous:
                    deadline = time.monotonic() + 60
                    while not client.volume_list().driver_open:
                        if time.monotonic() >= deadline:
                            raise RuntimeError("Classic driver did not open")
                        time.sleep(0.5)
                    result = volumes.attach(client, str(work))
                    if not result.ok:
                        raise RuntimeError(result)
                deadline = time.monotonic() + 60
                while time.monotonic() < deadline:
                    listing = client.volume_list()
                    entry = listing.by_path(str(work))
                    if entry and entry.mounted and not entry.read_only:
                        break
                    time.sleep(0.5)
                else:
                    raise RuntimeError(listing)
                print(entry, flush=True)
                probe = disk_probe.GuestProbe(channel)
                if previous:
                    prior = probe.stat(entry.drive, f"leg{leg - 1}.txt")
                    if prior.field("err") != "0" or prior.field("lglen") != "8":
                        raise RuntimeError(prior.body)
                print(
                    _assert_guest_write_stat(
                        probe, entry.drive, f"leg{leg}.txt", b"verified"
                    )
                )
                if leg < 2:
                    previous = root / f"snapshot-{leg}"
                    reply = rpc_save_snapshot(client, previous)
                    if not reply.get("ok"):
                        raise RuntimeError(reply)
            if leg == 2:
                # The guest may still have dirty HFS buffers in saved RAM. Inspect
                # the final private image only after Mac OS flushes them at shutdown.
                shutdown = guest.shutdown()
                if not shutdown["powerdown"] or shutdown["exit_code"] != 0:
                    raise RuntimeError(shutdown)
        print(fast_path.receipts(boot_log.read_text(errors="replace"),
                                 runner=f"work_disk-restore-{leg}"))
    saved = machfs.Volume()
    saved.read(work.read_bytes())
    for leg in range(3):
        if saved[f"leg{leg}.txt"].data != b"verified":
            raise RuntimeError(f"Work Disk lost the guest write from leg {leg}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("system", type=Path)
    args = parser.parse_args()
    for hot in (False, True):
        with tempfile.TemporaryDirectory() as tmp:
            cycle(args.system.resolve(), Path(tmp).resolve(), hot)
    print("PASS: startup and hot-attached Work Disk survived two restores each")
