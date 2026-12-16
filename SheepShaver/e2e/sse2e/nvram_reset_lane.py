"""Real app reset acceptance. This observes the owner; it authors no profiles/PRAM.

The Green disk is kept unchanged across reset: disk preferences may reapply its
colour. A separate clean-preferences import owns the explicit lavender check.
"""
from __future__ import annotations

import json
import os
import re
import stat
import subprocess
import sys
from pathlib import Path

from sse2e import hilite, siliconsheep
from sse2e import nvram_storage as storage
from sse2e.nvram_golden import read_json
from sse2e.nvram_app import AppRun, app_refusal, app_result_judge, cold_inject
from sse2e.nvram_lane import Monitor
from sse2e.siliconsheep import PackagedAcceptance


def inventory(directory: Path) -> dict:
    """Bounded no-follow bytes plus inode facts, including the old lock file."""
    if not stat.S_ISDIR(os.lstat(directory).st_mode):
        raise hilite.HarnessRefusal("reset namespace is not an owned directory")
    result = {}
    for path in directory.iterdir():
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
        with os.fdopen(fd, "rb") as stream:
            meta = os.fstat(stream.fileno())
            if not stat.S_ISREG(meta.st_mode) or meta.st_nlink != 1 or meta.st_size > 2*1024*1024:
                raise hilite.HarnessRefusal("unsafe reset namespace witness")
            raw = stream.read(2*1024*1024+1)
        if len(raw) != meta.st_size:
            raise hilite.HarnessRefusal("reset witness changed while reading")
        result[path.name] = {"size": len(raw), "sha256": storage.sha(raw),
                             "device": meta.st_dev, "inode": meta.st_ino}
    return result


def reset_proof(bundle: Path, old_id: str, before: dict, event: dict) -> dict:
    """An action exit alone is insufficient: verify its actual archived selection."""
    reset, profile = event.get("reset", {}), event.get("profile", {})
    new_id, nonce = reset.get("newDevice", ""), reset.get("nonce", "")
    if (event.get("event") != "nativeNvramReset" or reset.get("oldDevice") != old_id
            or not re.fullmatch("[0-9a-f]{32}", new_id) or new_id == old_id
            or not re.fullmatch("[0-9a-f]{32}", nonce)
            or profile.get("native_nvram_device") != new_id):
        raise hilite.GuestFailure("reset did not bind a fresh recorded device")
    archive = Path(reset.get("archive", ""))
    expected = bundle / ".nvram-resets" / nonce
    if archive != expected or archive.resolve() != expected.absolute():
        raise hilite.HarnessRefusal("reset archive is not this owned bundle/nonce")
    archived = inventory(archive / "native")
    if archived != before:
        raise hilite.GuestFailure("reset did not preserve all old bytes/inodes")
    fresh = inventory(bundle / "nvram-state")
    if set(fresh) != {"identity.json", "creation.json", "creation.intent.v1"}:
        raise hilite.GuestFailure("reset authored Store bytes/receipt or left stale state")
    journal = read_json(bundle / "nvram-state/creation.json")
    identity = read_json(bundle / "nvram-state/identity.json")
    if journal.get("identity") != identity or identity.get("id") != new_id:
        raise hilite.GuestFailure("reset creation metadata disagrees with selection")
    if (bundle / ".nvram-reset.pending").exists():
        raise hilite.GuestFailure("successful reset retained an unsettled barrier")
    return {"old_device": old_id, "new_device": new_id, "nonce": nonce,
            "archive": str(archive), "archived": archived, "fresh_metadata": fresh,
            "transaction": journal["transaction"]}


def genesis_proof(bundle: Path, reset: dict, reading: dict, lane, *, lavender: bool) -> dict:
    lane.native_reading(reading)
    receipt = read_json(bundle / "nvram-state/creation-committed.json")
    if (receipt.get("schema") != 1 or receipt.get("id") != reset["new_device"]
            or receipt.get("transaction") != reset["transaction"]
            or receipt.get("store_generation") != 1
            or receipt.get("context_sha256") != storage.CONTEXT
            or not re.fullmatch("[0-9a-f]{64}", receipt.get("store_payload_sha256", ""))):
        raise hilite.GuestFailure("reset boot lacks its actual fresh engine genesis receipt")
    try:
        decoded = storage.inspect(bundle / "nvram-state/state.v1", reset["new_device"])
    except ValueError as exc:
        raise hilite.GuestFailure(f"reset boot produced an invalid Store: {exc}") from exc
    if (decoded["selected_bank"] is None or decoded["partition_error"]
            or decoded["hiliteRGB"] != reading["hiliteRGB"]):
        raise hilite.GuestFailure("reset selected-bank bytes disagree with actual readback")
    if lavender and reading["hiliteRGB"] != lane.LAVENDER:
        raise hilite.GuestFailure("clean-preferences reset did not return guest-authored lavender")
    if inventory(Path(reset["archive"]) / "native") != reset["archived"]:
        raise hilite.GuestFailure("next boot changed the archived old settings")
    return {"receipt": receipt, "current_store": decoded, "reading": reading,
            "lavender_required": lavender}


def worker(args, lane) -> int:
    root = args.artifacts
    engine = getattr(args, "engine", None) or lane.BINARY
    if args.reset_arm is None:
        outcomes = []
        # hilite.main ends vncdotool's process-global reactor. Twisted cannot
        # restart it, so each independent Mac gets a fresh worker process.
        for arm in ("persisted-green", "clean-preferences"):
            command = [sys.executable, "-u", str(Path(lane.__file__).resolve()),
                       "--stage", "reset", "--backend", "app", "--reset-arm", arm,
                       "--system", str(args.system), "--app", str(args.app),
                       "--engine", str(engine),
                       "--artifacts", str(root)]
            with (root / f"{arm}.log").open("x") as output:
                code = subprocess.run(command, cwd=lane.REPO, stdout=output,
                                      stderr=subprocess.STDOUT).returncode
            outcomes.append({"arm": arm, "exit": code,
                             "artifacts": str(root / arm)})
            lane.write(root / "reset-result.json", {"backend": "app", "arms": outcomes,
                "verdict": lane.aggregate(outcomes)[0],
                "limits": "Green may reapply from disk; strict lavender uses clean preferences"})
            print(f"NVRAM-RESET-ARM: {arm} exit={code}", flush=True)
            if code:
                return code
        return 0
    adapter = PackagedAcceptance(args.app, root / "VMs", emulator=engine)
    # Packaged (SDL3 Console) launches open no VNC listener; authorise this process's
    # RPC input/SHM frame console ownership via --console-owner-pid in ui-test builds.
    adapter.console_owner_pid = os.getpid()
    results = []
    for arm in (args.reset_arm,):
        folder = root / arm
        folder.mkdir()
        request = folder / "create.json"
        siliconsheep.create_request(request, args.system)
        value = json.loads(request.read_text())
        value["sheepssl"] = "off"
        request.write_text(json.dumps(value, indent=2) + "\n")
        created = adapter.create(request, timeout=900)
        lane.write(folder / "created.json", created)
        profile = created["profile"]
        bundle = adapter.library / profile["id"]
        managed = Path(profile["system_disk"]).resolve()
        if (not profile.get("native_nvram_device") or managed == args.system.resolve()
                or managed.parent != bundle.resolve()):
            raise hilite.HarnessRefusal("reset stage needs a real app-owned default-On import")
        with Monitor(folder / "leases", engine) as monitor:
            def factory(*pargs, **kwargs):
                return AppRun(*pargs, adapter=adapter, profile=profile, **kwargs)
            def reset(run, label, *, lavender):
                current = adapter.profile(profile["id"])["profile"]
                old_id = current["native_nvram_device"]
                before = inventory(bundle / "nvram-state")
                lock = os.stat(bundle / ".storage.lock", follow_symlinks=False)
                event = adapter.one_shot("reset-native-nvram", "--id", profile["id"], timeout=90)
                lane.write(folder / f"{label}-action.json", event)
                proof = reset_proof(bundle, old_id, before, event)
                after_lock = os.stat(bundle / ".storage.lock", follow_symlinks=False)
                if (lock.st_dev, lock.st_ino) != (after_lock.st_dev, after_lock.st_ino):
                    raise hilite.GuestFailure("reset replaced the stable bundle lock")
                reading = lane.health_driver(run, label)
                proof["genesis"] = genesis_proof(bundle, proof, reading, lane, lavender=lavender)
                run.result.setdefault("resets", []).append(proof)
                lane.write(folder / f"{label}-proof.json", proof)
            def drive(run):
                if arm == "persisted-green":
                    hilite.drive(run)
                    for reading in run.result["readings"]:
                        lane.native_reading(reading)
                    if any(run.result[leg].get("verdict") != "PERSISTED" for leg in ("restart", "relaunch")):
                        raise hilite.GuestFailure("Green was not read back across actual Restart/fresh process")
                    old_id = adapter.profile(profile["id"])["profile"]["native_nvram_device"]
                    decoded = storage.inspect(bundle / "nvram-state/state.v1", old_id)
                    if decoded["hiliteRGB"] != lane.GREEN:
                        raise hilite.GuestFailure("reset source is not independently persisted Green")
                    lane.write(folder / "persisted-green-store.json", decoded)
                    reset(run, "after-green-reset", lavender=False)
                else:
                    prime = lane.health_driver(run, "clean-prime")
                    if prime["hiliteRGB"] != lane.LAVENDER:
                        raise hilite.GuestFailure("master is not the preregistered clean-preferences fixture")
                    reset(run, "clean-reset", lavender=True)
                    current = adapter.profile(profile["id"])["profile"]
                    cold_inject(bundle, "host-corruption", current["native_nvram_device"], folder)
                    app_refusal(run, folder)
                    reset(run, "refused-reset", lavender=True)
                run.result["stage_complete"] = True
            argv = ["--system", str(args.system), "--artifacts", str(folder / "guest"),
                    "--boot-timeout", "360", "--ready-timeout", "240",
                    "--colors", "Azul", "Green", "--persist-color", "Green",
                    "--store-witness", "[NVRAM-NATIVE-WIRE] OWNER admitted"]
            rc = hilite.main(argv, observer=monitor, driver=drive, run_factory=factory,
                             result_judge=app_result_judge(lane.stage_judge))
        results.append({"arm": arm, "exit": rc, "monitor_errors": monitor.errors})
        lane.write(folder / "arm-result.json", {"backend": "app", "arms": results,
            "limits": "disk appearance may reapply Green; lavender is required only on clean-preferences import"})
        if monitor.errors:
            raise hilite.HarnessRefusal("; ".join(monitor.errors))
        if rc:
            return rc
    return 0
