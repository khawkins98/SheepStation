#!/usr/bin/env python3
"""Bounded, read-only QEMU RAM-geometry observations; never a boot verdict.

Use a nonexistent evidence directory. The reviewed rig owns process cleanup;
this observer binds its socket to that directory's PID receipt, not log output.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "SheepShaver/e2e"))
from sse2e.qemu_ui import QmpClient  # noqa: E402


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--iso", type=Path, required=True)
    parser.add_argument("--ram-mib", type=int, choices=(256, 512), required=True)
    args = parser.parse_args()
    out, iso = args.out.resolve(), args.iso.resolve(strict=True)
    out.mkdir(exist_ok=False)
    # Identity is recorded before launch and checked again after reaping. No
    # disk is attached; the rig presents this ISO as a read-only CD-ROM.
    source = {"path": str(iso), "sha256": sha256(iso),
              "stat": [iso.stat().st_dev, iso.stat().st_ino, iso.stat().st_size]}
    command = [str(ROOT / "SheepShaver/tools/ns-boot-lock.sh"), "shared",
               "--purpose", "ram512-spike-oracle", "--wait", "120", "--",
               str(ROOT / "SheepShaver/tools/qemu-rig.sh"),
               "--rundir", str(out), "--ram-mib", str(args.ram_mib),
               "--timeout", "65", "--no-probes", "--no-vnc", "--qmp", "--quit"]
    env = os.environ.copy()
    for key in tuple(env):
        if key.startswith("QEMU_") or key == "CD_IMAGE":
            del env[key]
    env.update(CD_IMAGE=str(iso), QEMU_EXTRA_ARGS="-cpu 7400 -nic none")
    record = {"schema": "ram512-oracle-observation/1", "source": source,
              "command": command, "ram_mib": args.ram_mib,
              "observer_sha256": sha256(Path(__file__)),
              "limits": "QEMU/OpenBIOS topology; no NewSheep support or VM-policy claim"}
    (out / "invocation.json").write_text(json.dumps(record, indent=2) + "\n")
    with (out / "rig.stdout").open("x") as stdout:
        proc = subprocess.Popen(command, cwd=ROOT, env=env, stdout=stdout,
                                stderr=subprocess.STDOUT)
        client = None
        try:
            deadline = time.monotonic() + 145
            policy = {}
            while time.monotonic() < deadline and proc.poll() is None:
                policy_path = out / "run-policy.txt"
                if policy_path.exists():
                    policy = dict(line.split("=", 1) for line in
                                  policy_path.read_text().splitlines() if "=" in line)
                if ((out / "qmp.sock").exists() and (out / "qemu.pid").exists()
                        and "t0_epoch" in policy):
                    break
                time.sleep(0.2)
            else:
                raise RuntimeError("FATAL-HARNESS: no exact live oracle receipt/socket")
            pid = int((out / "qemu.pid").read_text())
            os.kill(pid, 0)
            argv = subprocess.check_output(["ps", "-p", str(pid), "-o", "command="],
                                           text=True).strip()
            if str(out / "qmp.sock") not in argv:
                raise RuntimeError("FATAL-HARNESS: PID does not own intended QMP socket")
            record.update(qemu_pid=pid, qemu_argv=argv, t0_epoch=int(policy["t0_epoch"]))
            with QmpClient(str(out / "qmp.sock"), timeout=5).connect() as client:
                record["blocks"] = client.execute("query-block")
                inserted = [b["inserted"] for b in record["blocks"] if "inserted" in b]
                if len(inserted) != 1 or inserted[0].get("ro") is not True:
                    raise RuntimeError("FATAL-HARNESS: expected one read-only CD medium")
                for index, when in enumerate((30, 35, 40)):
                    while time.time() < record["t0_epoch"] + when:
                        if proc.poll() is not None:
                            raise RuntimeError("FATAL-HARNESS: rig exited before observation")
                        time.sleep(0.2)
                    sample = {"requested_t": when, "actual_t": time.time() - record["t0_epoch"]}
                    client.execute("stop")
                    try:
                        sample["status"] = client.execute("query-status")
                        if sample["status"]["running"]:
                            raise RuntimeError("FATAL-HARNESS: CPU did not stop")
                        sample["reads"] = {}
                        # The two KDP/IRP aliases are hypotheses, not established
                        # authority. Preserve registers and raw reads so an
                        # unmapped or MMU-off sample cannot become a measured zero.
                        for cmd in ("info registers", "x /8wx 0x100", "x /2hx 0xaf0",
                                    "x /8wx 0x5fffe6a0", "x /64wx 0x5fff4dc0",
                                    "x /8wx 0x68ffe6a0", "x /64wx 0x68ff4dc0",
                                    "xp /4wx 0xf10000"):
                            sample["reads"][cmd] = client.execute(
                                "human-monitor-command", **{"command-line": cmd})
                        regs = sample["reads"]["info registers"]
                        sdr1 = re.search(r"SDR1\s+([0-9a-fA-F]+)", regs)
                        sprg0 = re.search(r"SPRG0\s+([0-9a-fA-F]+)", regs)
                        if sdr1 and sprg0:
                            # Match two runtime authorities for KDP rather than
                            # assuming a logical alias or using a sampled stack.
                            kdp = (int(sdr1[1], 16) & 0xffff0000) - 0x2000
                            if kdp == int(sprg0[1], 16) and 0x2000 <= kdp < args.ram_mib << 20:
                                sample["physical_kdp"] = kdp
                                for address, count in ((kdp - 0x20, 1), (kdp + 0x6a0, 8)):
                                    cmd = f"xp /{count}wx 0x{address:x}"
                                    sample["reads"][cmd] = client.execute(
                                        "human-monitor-command", **{"command-line": cmd})
                                ptr = sample["reads"][f"xp /1wx 0x{kdp - 0x20:x}"]
                                words = re.findall(r"0x([0-9a-fA-F]{8})", ptr)
                                if len(words) == 1:
                                    irp = int(words[0], 16)
                                    if 0 < irp and irp + 0xec0 <= args.ram_mib << 20:
                                        sample["physical_irp"] = irp
                                        cmd = f"xp /64wx 0x{irp + 0xdc0:x}"
                                        sample["reads"][cmd] = client.execute(
                                            "human-monitor-command", **{"command-line": cmd})
                        client.execute("screendump", filename=str(out / f"sample-{index}.ppm"))
                    except BaseException as exc:
                        sample["observation_error"] = str(exc)
                        raise
                    finally:
                        # Seal the reads before resume: a failed cont must not
                        # erase the evidence gathered while the CPU was paused.
                        sample_path = out / f"sample-{index}.json"
                        sample_path.write_text(json.dumps(sample, indent=2) + "\n")
                        try:
                            client.execute("cont")
                            sample["resume"] = "QMP cont acknowledged"
                        except BaseException as exc:
                            sample["resume_error"] = str(exc)
                            raise
                        finally:
                            sample_path.write_text(json.dumps(sample, indent=2) + "\n")
            record["rig_exit"] = proc.wait(timeout=65)
        except BaseException as exc:
            record["error"] = str(exc)
            # Signal only our direct lock-wrapper child. It forwards TERM and
            # waits for the rig's exact-PID cleanup; never kill by process name.
            if proc.poll() is None:
                proc.terminate()
            record["rig_exit"] = proc.wait(timeout=65)
        finally:
            if client is not None:
                (out / "qmp-transcript.json").write_text(json.dumps(client.transcript, indent=2) + "\n")
                (out / "qmp-requests.json").write_text(json.dumps(client.sealed_request_record(), indent=2) + "\n")
            record["source_unchanged"] = (source["sha256"] == sha256(iso) and source["stat"] ==
                                          [iso.stat().st_dev, iso.stat().st_ino, iso.stat().st_size])
            if "qemu_pid" in record:
                try:
                    os.kill(record["qemu_pid"], 0)
                    record["qemu_reaped"] = False
                except ProcessLookupError:
                    record["qemu_reaped"] = True
            (out / "result.json").write_text(json.dumps(record, indent=2) + "\n")
    print(json.dumps({k: record.get(k) for k in
                      ("ram_mib", "rig_exit", "error", "source_unchanged", "qemu_reaped")}))
    return int(bool(record.get("error")) or record.get("rig_exit") != 0
               or not record.get("source_unchanged") or not record.get("qemu_reaped"))


if __name__ == "__main__":
    raise SystemExit(main())
