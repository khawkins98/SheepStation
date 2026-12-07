#!/usr/bin/env python3
"""Guide one owned QEMU 9.2.2 install arm to the installer Start screen.

This is a visual input controller, not a screen classifier. The operator reads
each QMP frame and explicitly acknowledges its state. Only ``--copy-oracle``
admits one Start click after a separate pointer-frame attestation. QEMU rig
and shared-host lease are owned by the separate launch process.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import select
import socket
import subprocess
import sys
import time

from sse2e.qemu_ui import (
    QmpClient, QmpError, ScreendumpRecorder, installer_block_backings,
    installer_blockstats_delta, installer_blockstats_snapshot,
    verify_qmp_request_reply_frames,
)


STAGES = (
    "cd-finder", "utilities", "drive-setup", "target-selected",
    "init-confirm", "initialized", "cd-root", "welcome", "destination",
    "information", "license", "license-confirm", "installer-start-ready",
)
COPY_STAGES = (STAGES[:STAGES.index("initialized") + 1] +
               ("finder-after-drive-setup",) +
               STAGES[STAGES.index("initialized") + 1:])
MAX_SECONDS = 900
COPY_MAX_SECONDS = 5400
COPY_POLL_SECONDS = 30
GUEST_PC_MAX_SAMPLES = 16
GUEST_PC_WINDOW_SECONDS = 8 * 60
GUEST_PC_MIN_FLAT_INTERVALS = 3
GUEST_PC_REPLY_BYTES = 4096
# Metadata writes can happen before copy. A completion claim needs substantial
# same-run CD reads and target writes, plus an explicit completion UI witness.
# This threshold is conservative and may refuse a real but unusually small copy.
COPY_MIN_BYTES = 32 * 1024 * 1024
MAX_ACTIONS_PER_STAGE = 12
MAX_MOVE = 300
ISO_SHA256 = "ba65d1ec2d6a3892233fabb555ca4ede7ff02156e5c671117d5a5d5ed440189d"
ROM_SHA256 = "281d53dcbb1037e4b0aac7592604877e1553708488c84f3f9f691986a396a9e8"


def fields(path: Path) -> dict[str, str]:
    result: dict[str, str] = {}
    for line in path.read_text().splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            if key in result:
                raise RuntimeError(f"duplicate derive key: {key}")
            result[key] = value
    return result


def admit(run: Path) -> tuple[dict[str, str], int, str, str]:
    if not run.is_absolute():
        raise RuntimeError("run directory must be absolute")
    record = fields(run / "derive-record.txt")
    if record.get("installer_variant") != "9.2.2-v02.27" or \
            record.get("guest_ram_mib") != "256" or \
            record.get("vnc_enabled") != "yes":
        raise RuntimeError("run is not the pinned 9.2.2, 256 MiB, VNC arm")
    for key, filename in (("qmp_socket", "qmp.sock"),):
        if record.get(key) != str(run / filename):
            raise RuntimeError(f"derive {key} does not name owned run")
    pid = int((run / "qemu.pid").read_text().strip())
    if pid <= 1:
        raise RuntimeError("invalid QEMU pid")
    os.kill(pid, 0)
    process = subprocess.check_output(
        ["ps", "-ww", "-p", str(pid), "-o", "pid=,ppid=,lstart=,command="],
        text=True, timeout=5).strip()
    for key in ("qemu_bin", "clone_path", "installer_cd_path", "qmp_socket"):
        if not record.get(key) or record[key] not in process:
            raise RuntimeError(f"live QEMU command lacks derive {key}")
    if str(run / "mon.sock") not in process:
        raise RuntimeError("live QEMU command lacks owned HMP socket")
    if not Path(record["clone_path"]).is_file() or \
            not Path(record["installer_cd_path"]).is_file():
        raise RuntimeError("derived media disappeared")
    media = json.loads((run / "installer-922-media.json").read_text())
    if media.get("schema") != "qemu-922-installer-media/1" or \
            media.get("sourceIso", {}).get("sha256") != ISO_SHA256 or \
            media.get("sourceRom", {}).get("sha256") != ROM_SHA256 or \
            media.get("privateCd", {}).get("romReadbackSha256") != ROM_SHA256 or \
            media.get("privateCd", {}).get("path") != record["installer_cd_path"] or \
            media.get("targetSource", {}).get("size") != 4294967296:
        raise RuntimeError("pinned 9.2.2 media receipt does not admit this run")
    return record, pid, process, hashlib.sha256(process.encode()).hexdigest()[:16]


def validate_hmp_commands(commands: tuple[str, ...]) -> None:
    """Admit only mouse input or the single Drive Setup Cmd-Q sequence."""
    if commands == ("sendkey meta_l-q",):
        return
    if not commands:
        raise ValueError("empty HMP input sequence")
    for command in commands:
        parts = command.split()
        if parts[:1] == ["mouse_move"] and len(parts) == 3:
            if any(abs(int(value)) > MAX_MOVE for value in parts[1:]):
                raise ValueError("relative mouse delta exceeds bound")
        elif parts not in (["mouse_button", "0"], ["mouse_button", "1"]):
            raise ValueError(f"HMP command outside input allowlist: {command}")


def hmp(run: Path, commands: tuple[str, ...], *, fast: bool = False) -> str:
    """Send an allowlisted input sequence; retain QEMU's own monitor response.

    A double-click must share one HMP connection and a short inter-click delay.
    Waiting for each prompt separately exceeds Finder's double-click interval.
    """
    validate_hmp_commands(commands)
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.settimeout(3)
    try:
        sock.connect(str(run / "mon.sock"))
        sock.recv(65536)  # HMP greeting/prompt, not an action reply.
        raw = bytearray()
        for command in commands:
            sock.sendall((command + "\n").encode("ascii"))
            if fast:
                time.sleep(0.10)
            else:
                time.sleep(0.15)
        deadline = time.monotonic() + 3
        sock.settimeout(0.2)
        while time.monotonic() < deadline:
            try:
                chunk = sock.recv(65536)
            except socket.timeout:
                continue
            if not chunk:
                break
            raw.extend(chunk)
            if raw.count(b"(qemu)") >= len(commands):
                break
        reply = raw.decode("utf-8", errors="replace")
        if raw.count(b"(qemu)") < len(commands) or \
                any(word in reply.lower() for word in ("unknown command", "invalid parameter", "error:")):
            raise RuntimeError(f"HMP mouse reply incomplete or rejected: {reply!r}")
        return reply
    finally:
        sock.close()


def input_commands(parts: list[str]) -> tuple[tuple[str, ...], bool]:
    if parts[0] == "move" and len(parts) == 3:
        dx, dy = int(parts[1]), int(parts[2])
        if abs(dx) > MAX_MOVE or abs(dy) > MAX_MOVE:
            raise ValueError("relative mouse delta exceeds bound")
        return (f"mouse_move {dx} {dy}",), False
    if parts == ["click"]:
        return ("mouse_button 1", "mouse_button 0"), False
    if parts == ["double"]:
        return ("mouse_button 1", "mouse_button 0",
                "mouse_button 1", "mouse_button 0"), True
    raise ValueError("input: move DX DY | click | double")


def row_geometry(checkpoint: dict) -> tuple[int, int]:
    geometry = checkpoint.get("geometry")
    if not isinstance(geometry, list) or len(geometry) != 2 or \
            any(not isinstance(value, int) or value <= 0 for value in geometry):
        raise RuntimeError("checkpoint lacks a valid frame geometry")
    return geometry[0], geometry[1]


def admit_drive_setup_quit_arm(armed: dict | None, checkpoints: list[dict],
                               now: float) -> None:
    """One inspected Drive Setup frame must still be current for Cmd-Q."""
    if armed is None or not checkpoints or checkpoints[-1] is not armed or \
            now - armed["epoch"] > 30:
        raise RuntimeError("Drive Setup Cmd-Q needs a fresh armed frame")


def copy_deltas(start_ready: dict, completed: dict) -> dict:
    """Require copy-sized I/O AFTER the Start-ready QMP frame.

    This is only a liveness guard. Counters alone cannot distinguish a copy
    from other guest writes, so the operator must separately inspect a clear
    installer completion frame before recording that outcome.
    """
    delta = installer_blockstats_delta(start_ready["blockstats"],
                                       completed["blockstats"])
    if delta["installer-cd"]["rd_bytes"] < COPY_MIN_BYTES or \
            delta["install-target"]["wr_bytes"] < COPY_MIN_BYTES:
        raise RuntimeError("copy completion lacks 32 MiB CD reads and target writes")
    return delta


def media_io_signature(row: dict) -> tuple[int, ...]:
    """Use both devices' byte and operation counters for a flat-I/O trigger."""
    return tuple(row["blockstats"][node][field]
                 for node in ("installer-cd", "install-target")
                 for field in ("rd_bytes", "wr_bytes", "rd_operations", "wr_operations"))


def parse_ppc_registers(raw: str) -> dict[str, str]:
    """Extract unique PPC fields; retain raw QEMU text if its format differs."""
    result: dict[str, str] = {}
    for name in ("NIP", "LR", "MSR"):
        values = re.findall(rf"\b{name}\s*(?:=|:)?\s*(?:0x)?([0-9a-fA-F]{{1,16}})\b",
                            raw, flags=re.IGNORECASE)
        if len(values) == 1:
            result[name] = f"0x{int(values[0], 16):x}"
    return result


def bounded_reply(raw: str) -> dict:
    """Bound duplicate display text while hashing the full decoded QMP reply."""
    data = raw.encode("utf-8", errors="replace")
    return {
        "text": data[:GUEST_PC_REPLY_BYTES].decode("utf-8", errors="ignore"),
        "utf8Bytes": len(data), "sha256": hashlib.sha256(data).hexdigest(),
        "truncated": len(data) > GUEST_PC_REPLY_BYTES,
    }


def admitted_diagnostic_refusal(error: QmpError, samples: list[dict]) -> list[str]:
    """Name only the exact diagnostic error the generic QMP join rejects."""
    refused_ids = [sample["commandId"] for sample in samples
                   if sample["outcome"] == "refused" and
                   "refusal" in sample]
    if str(error) not in {f"QMP request {command_id!r} returned an error"
                          for command_id in refused_ids}:
        raise error
    return refused_ids


class GuestPcDiagnostic:
    """Default-off bounded QMP register samples, never a hang classifier.

    Three *intervals* of unchanged media counters must follow an observed
    copy-running checkpoint. This guards against sampling early installer
    metadata writes and calling one recurring PC a stalled guest task.
    """

    def __init__(self) -> None:
        self.previous_signature: tuple[int, ...] | None = None
        self.previous_sequence: int | None = None
        self.flat_intervals = 0
        self.first_sample_epoch: float | None = None
        self.last_sample_epoch: float | None = None
        self.samples: list[dict] = []
        self.disabled = False

    def eligible(self, row: dict) -> bool:
        if self.disabled or row["stage"] != "copy-running":
            return False
        sequence = row["sequence"]
        if self.previous_sequence is not None and sequence <= self.previous_sequence:
            raise RuntimeError("guest-PC diagnostic checkpoint sequence regressed")
        signature = media_io_signature(row)
        self.flat_intervals = (self.flat_intervals + 1
                               if signature == self.previous_signature else 0)
        self.previous_signature = signature
        self.previous_sequence = sequence
        if self.flat_intervals < GUEST_PC_MIN_FLAT_INTERVALS or \
                len(self.samples) >= GUEST_PC_MAX_SAMPLES:
            return False
        if self.first_sample_epoch is not None and \
                row["epoch"] - self.first_sample_epoch > GUEST_PC_WINDOW_SECONDS:
            return False
        if self.last_sample_epoch is not None and \
                row["epoch"] - self.last_sample_epoch < COPY_POLL_SECONDS:
            return False
        return True

    def maybe_sample(self, qmp: QmpClient, row: dict) -> dict | None:
        """Record the exact reply/id with the checkpoint that admitted it."""
        if not self.eligible(row):
            return None
        if self.first_sample_epoch is None:
            self.first_sample_epoch = row["epoch"]
        self.last_sample_epoch = row["epoch"]
        record = {
            "schema": "qemu-922-guest-pc-sample/1",
            "epoch": time.time(), "checkpointEpoch": row["epoch"],
            "checkpointSequence": row["sequence"], "frame": row["frame"],
            "pid": row["pid"], "startToken": row["startToken"],
            "status": row["status"], "blockstats": row["blockstats"],
            "flatIntervals": self.flat_intervals,
            "command": "human-monitor-command: info registers",
            "outcome": "attempted-unjoined",
        }
        self.samples.append(record)
        try:
            raw = qmp.execute("human-monitor-command", **{"command-line": "info registers"})
        except QmpError:
            # Only a matched QMP error reply is an explicit refusal. A timeout
            # or broken transport is an unjoined observation and still raises.
            request = qmp.requests[-1]
            record["commandId"] = request["id"]
            replies = [item["message"] for item in qmp.transcript
                       if item["kind"] == "reply" and
                       item["message"].get("id") == request["id"]]
            if len(replies) != 1 or "error" not in replies[0]:
                raise
            record.update(outcome="refused", refusal=bounded_reply(json.dumps(
                replies[0]["error"], sort_keys=True, ensure_ascii=False)))
            self.disabled = True
        else:
            request = qmp.requests[-1]
            if request["execute"] != "human-monitor-command" or \
                    request["arguments"] != {"command-line": "info registers"}:
                raise RuntimeError("guest-PC command identity changed")
            record["commandId"] = request["id"]
            record["rawReply"] = bounded_reply(raw if isinstance(raw, str)
                                                else json.dumps(raw, sort_keys=True))
            if not isinstance(raw, str) or re.search(
                    r"unknown command|invalid parameter|not supported|unsupported|error:", raw,
                    flags=re.IGNORECASE):
                record["outcome"] = "refused"
                self.disabled = True
            else:
                record["registers"] = parse_ppc_registers(raw)
                record["outcome"] = ("sampled" if len(record["registers"]) == 3
                                     else "raw-unparsed")
                if record["outcome"] == "raw-unparsed":
                    self.disabled = True
        return record


def admit_copy_plan(run: Path, record: dict[str, str] | None = None) -> dict:
    """Bind the opt-in controller to a long, owned rig launch and live policy."""
    plan = json.loads((run.parent / "launch-plan.json").read_text())
    policy = fields(run / "run-policy.txt")
    argv = plan.get("argv")
    if not isinstance(argv, list) or \
            any(flag not in argv or argv.index(flag) + 1 >= len(argv)
                for flag in ("--timeout", "--rundir")):
        raise RuntimeError("copy launch plan lacks bounded timeout or run directory")
    try:
        t0_epoch = int(policy["t0_epoch"])
    except (KeyError, ValueError) as exc:
        raise RuntimeError("copy rig lacks a QEMU t0 epoch") from exc
    if t0_epoch <= 0 or plan.get("schema") != "qemu-922-visual-launch-plan/1" or \
            plan.get("mode") != "copy-oracle" or \
            plan.get("rigTimeoutSeconds") != COPY_MAX_SECONDS or \
            plan.get("blankTargetSource", {}).get("size") != 4294967296 or \
            argv.count("--timeout") != 1 or \
            argv[argv.index("--timeout") + 1] != str(COPY_MAX_SECONDS) or \
            plan.get("blankTargetSource", {}).get("path") != str(run.parent / "blank-4g-source.dsk") or \
            not all(flag in argv for flag in ("--qmp", "--vnc", "--quit")) or \
            argv.count("--rundir") != 1 or \
            argv[argv.index("--rundir") + 1] != str(run) or \
            policy.get("timeout_secs") != str(COPY_MAX_SECONDS):
        raise RuntimeError("copy controller requires the exact opt-in 5400 s rig")
    if record is not None and (record.get("source_path_resolved") !=
                               plan["blankTargetSource"]["path"] or
                               record.get("source_ident") !=
                               plan["blankTargetSource"].get("devIno") or
                               record.get("clone_snapshot") != "off" or
                               record.get("installer_cd_read_only") != "yes"):
        raise RuntimeError("copy derive source/clone identity differs from launch plan")
    plan["admittedT0Epoch"] = t0_epoch
    return plan


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run", required=True, type=Path,
                        help="already running, privately derived QEMU rig directory")
    parser.add_argument("--out", required=True, type=Path,
                        help="new controller evidence directory")
    parser.add_argument("--copy-oracle", action="store_true",
                        help="opt in to one Start click and bounded copy observation")
    parser.add_argument("--guest-pc-diagnostic", action="store_true",
                        help="opt in to bounded QEMU info registers samples after flat copy I/O")
    parser.add_argument("--limit-seconds", type=int)
    args = parser.parse_args()
    if args.guest_pc_diagnostic and not args.copy_oracle:
        parser.error("guest-PC diagnostic requires --copy-oracle")
    ceiling = COPY_MAX_SECONDS if args.copy_oracle else MAX_SECONDS
    if args.limit_seconds is None:
        args.limit_seconds = ceiling
    if not 60 <= args.limit_seconds <= ceiling:
        parser.error(f"limit must be 60..{ceiling} seconds")
    if args.copy_oracle and args.limit_seconds != COPY_MAX_SECONDS:
        parser.error("copy oracle uses the rig's fixed natural 5400 s bound")
    stages = COPY_STAGES if args.copy_oracle else STAGES
    run = args.run.resolve(strict=True)
    record, pid, process, token = admit(run)
    copy_plan = admit_copy_plan(run, record) if args.copy_oracle else None
    args.out.mkdir(parents=True, exist_ok=False)
    out = args.out.resolve()
    identity = {
        "schema": "qemu-922-visual-route-identity/1", "pid": pid,
        "ps": process, "startToken": token, "derive": record,
        "controllerLimitSeconds": args.limit_seconds,
        "copyOracle": args.copy_oracle, "copyPlan": copy_plan,
    }
    if args.guest_pc_diagnostic:
        identity["guestPcDiagnostic"] = True
    (out / "identity.json").write_text(json.dumps(identity, indent=2) + "\n")
    started = time.monotonic()
    # End QMP collection before the rig's own terminal screendump and exact-PID
    # quit, so a natural rig timeout can never turn a complete request/frame
    # ledger into an unjoined final request. The rig still runs to 5400 s.
    budget = args.limit_seconds
    if copy_plan is not None:
        budget = min(budget, copy_plan["admittedT0Epoch"] + COPY_MAX_SECONDS -
                     20 - time.time())
        if budget <= 0:
            raise RuntimeError("copy rig has too little live window left")
    deadline = started + budget
    nonce = secrets.token_hex(8)
    frames = []
    checkpoints = []
    stage = 0
    actions = 0
    last_observed_action = -1
    next_sequence = 0
    result = "inconclusive"
    final_click_sent = False
    phase = "route"
    start_ready_row = None
    start_arm_row = None
    copy_start_row = None
    copy_started_row = None
    copy_complete_row = None
    copy_delta = None
    guest_pc = GuestPcDiagnostic() if args.guest_pc_diagnostic else None
    diagnostic_qmp_refused = False
    start_click_attempted = False
    start_clicked = False
    drive_setup_arm_row = None
    drive_setup_quit_attempted = False
    drive_setup_quit_sent = False
    action_log = out / "actions.jsonl"
    with QmpClient(run / "qmp.sock", timeout=20).connect() as qmp:
        recorder = ScreendumpRecorder(qmp, out, nonce, pid=pid,
                                      start_token=token)
        nodes = installer_block_backings(qmp.execute("query-named-block-nodes"),
            installer_cd=record["installer_cd_path"],
            install_target=record["clone_path"])

        def checkpoint(label: str) -> dict:
            nonlocal next_sequence, last_observed_action
            os.kill(pid, 0)
            status = qmp.execute("query-status")
            if status.get("status") != "running":
                raise RuntimeError(f"QEMU stopped: {status}")
            stats = installer_blockstats_snapshot(qmp.execute("query-blockstats"))
            current = installer_block_backings(qmp.execute("query-named-block-nodes"),
                installer_cd=record["installer_cd_path"],
                install_target=record["clone_path"])
            if current != nodes:
                raise RuntimeError("live media backing changed")
            stage_name = stages[stage] if phase == "route" else phase
            shot = recorder.capture(label, epoch=0, step=stage_name)
            # The QMP frame is the source of truth; PNG is a viewing copy.
            from PIL import Image
            with Image.open(shot.path) as image:
                geometry = list(image.size)
                png = shot.path.with_suffix(".png")
                image.save(png)
            frames.append(shot)
            next_sequence += 1
            row = {"schema": "qemu-922-visual-checkpoint/1",
                   "sequence": next_sequence, "epoch": time.time(),
                   "stage": stage_name, "label": label, "pid": pid,
                   "startToken": token, "status": status,
                   "nodes": current, "blockstats": stats,
                   "frame": shot.as_record(), "png": str(png),
                   "geometry": geometry,
                   "actionCount": actions}
            (out / f"checkpoint-{next_sequence:03d}.json").write_text(
                json.dumps(row, indent=2) + "\n")
            checkpoints.append(row)
            last_observed_action = actions
            print(f"FRAME {stage_name} {png} target_wr={stats['install-target']['wr_bytes']}",
                  flush=True)
            return row

        try:
            checkpoint("baseline")
            menu = "move DX DY | click | double | frame | accept STAGE | stop"
            if args.copy_oracle:
                menu += " | arm-drive-setup-quit | quit-drive-setup | arm-start | click-start"
            print(f"Commands: {menu}", flush=True)
            print("Inspect each PNG. Start is clicked only after --copy-oracle and arm-start.",
                  flush=True)
            while time.monotonic() < deadline:
                remaining = deadline - time.monotonic()
                poll = min(max(0, remaining), COPY_POLL_SECONDS) if \
                    phase in ("copy-start-sent", "copy-running") else max(0, remaining)
                if not select.select([sys.stdin], [], [], poll)[0]:
                    if phase in ("copy-start-sent", "copy-running") and \
                            remaining > COPY_POLL_SECONDS:
                        row = checkpoint(f"copy-poll-{next_sequence + 1}")
                        if guest_pc is not None:
                            sample = guest_pc.maybe_sample(qmp, row)
                            if sample is not None:
                                (out / "guest-pc-samples.json").write_text(
                                    json.dumps(guest_pc.samples, indent=2) + "\n")
                        continue
                    break
                line = sys.stdin.readline()
                if not line:
                    break
                parts = line.strip().split()
                if not parts:
                    continue
                if parts == ["stop"]:
                    break
                if parts == ["frame"]:
                    checkpoint(f"manual-{next_sequence + 1}")
                    continue
                if phase == "copy-start":
                    if parts == ["arm-start"]:
                        row = checkpoints[-1]
                        if actions == 0 or last_observed_action != actions or \
                                row_geometry(row) != (640, 480) or \
                                time.time() - row["epoch"] > 30:
                            raise RuntimeError("arm-start needs a fresh post-move 640x480 pointer frame")
                        start_arm_row = row
                        with action_log.open("a") as log:
                            log.write(json.dumps({"epoch": time.time(),
                                "kind": "operator-attestation",
                                "stage": "pointer-over-start", "frame": row["frame"],
                                "visualClassification": "operator, not automated"}) + "\n")
                        print("START ARMED for exactly one click; inspect pointer before sending click-start",
                              flush=True)
                        continue
                    if parts == ["click-start"]:
                        if start_arm_row is None or checkpoints[-1] is not start_arm_row or \
                                time.time() - start_arm_row["epoch"] > 30:
                            raise RuntimeError("click-start needs a fresh arm-start frame")
                        checkpoint(f"pre-start-{next_sequence + 1}")
                        if time.time() - start_arm_row["epoch"] > 30:
                            raise RuntimeError("Start arm expired during pre-click QMP checks")
                        commands, fast = input_commands(["click"])
                        entry = {"epoch": time.time(), "kind": "hmp-attempt",
                                 "pid": pid, "stage": "copy-start",
                                 "commands": commands, "preFrame": frames[-1].as_record()}
                        with action_log.open("a") as log:
                            log.write(json.dumps(entry) + "\n")
                        start_click_attempted = True
                        result = "start-click-attempted-inconclusive"
                        reply = hmp(run, commands, fast=fast)
                        with action_log.open("a") as log:
                            log.write(json.dumps({**entry, "epoch": time.time(),
                                "kind": "hmp-reply", "reply": reply}) + "\n")
                        start_clicked = True
                        result = "start-click-sent-inconclusive"
                        phase = "copy-start-sent"
                        time.sleep(0.5)
                        copy_start_row = checkpoint(f"post-start-{next_sequence + 1}")
                        print("START CLICK SENT: inspect copy/progress UI, then accept copy-started",
                              flush=True)
                        continue
                    if parts[0] != "move":
                        raise RuntimeError("copy-start admits move, arm-start, click-start, frame, stop")
                    start_arm_row = None
                elif phase == "copy-start-sent":
                    if parts == ["accept", "copy-started"]:
                        row = checkpoints[-1]
                        if time.time() - row["epoch"] > 30:
                            raise RuntimeError("copy-started needs a fresh QMP frame")
                        copy_started_row = row
                        with action_log.open("a") as log:
                            log.write(json.dumps({"epoch": time.time(),
                                "kind": "operator-attestation",
                                "stage": "copy-started", "frame": row["frame"],
                                "visualClassification": "operator, not automated"}) + "\n")
                        result = "copy-running-inconclusive"
                        phase = "copy-running"
                        print("COPY OBSERVATION: no further mouse input; frame or accept copy-completed",
                              flush=True)
                        continue
                    raise RuntimeError("copy-start-sent admits frame, accept copy-started, stop")
                elif phase == "copy-running":
                    if parts == ["accept", "copy-completed"]:
                        row = checkpoints[-1]
                        if copy_started_row is None or time.time() - row["epoch"] > 30:
                            raise RuntimeError("copy completion needs a fresh QMP frame")
                        copy_delta = copy_deltas(start_ready_row, row)
                        copy_complete_row = row
                        with action_log.open("a") as log:
                            log.write(json.dumps({"epoch": time.time(),
                                "kind": "operator-attestation",
                                "stage": "copy-completed", "frame": row["frame"],
                                "visualClassification": "operator, not automated",
                                "copyDelta": copy_delta}) + "\n")
                        result = "operator-attested-copy-completed"
                        break
                    raise RuntimeError("copy-running admits frame, accept copy-completed, stop")
                if phase == "route" and stages[stage] == "finder-after-drive-setup":
                    if parts == ["arm-drive-setup-quit"]:
                        row = checkpoints[-1]
                        if drive_setup_quit_attempted or actions != 0 or \
                                last_observed_action != actions or \
                                row_geometry(row) != (640, 480) or \
                                time.time() - row["epoch"] > 30:
                            raise RuntimeError("Cmd-Q arm needs a fresh inspected Drive Setup frame")
                        drive_setup_arm_row = row
                        with action_log.open("a") as log:
                            log.write(json.dumps({"epoch": time.time(),
                                "kind": "operator-attestation",
                                "stage": "drive-setup-frontmost-before-quit",
                                "frame": row["frame"],
                                "visualClassification": "operator, not automated"}) + "\n")
                        print("DRIVE SETUP QUIT ARMED; send quit-drive-setup within 30 s",
                              flush=True)
                        continue
                    if parts == ["quit-drive-setup"]:
                        if drive_setup_quit_attempted or actions != 0 or \
                                row_geometry(checkpoints[-1]) != (640, 480):
                            raise RuntimeError("Drive Setup quit requires one calibrated request")
                        admit_drive_setup_quit_arm(drive_setup_arm_row, checkpoints,
                                                   time.time())
                        checkpoint(f"pre-drive-setup-quit-{next_sequence + 1}")
                        if time.time() - drive_setup_arm_row["epoch"] > 30:
                            raise RuntimeError("Drive Setup Cmd-Q arm expired during pre-key QMP checks")
                        commands = ("sendkey meta_l-q",)
                        entry = {"epoch": time.time(), "kind": "hmp-attempt",
                                 "pid": pid, "stage": stages[stage],
                                 "commands": commands, "preFrame": frames[-1].as_record()}
                        with action_log.open("a") as log:
                            log.write(json.dumps(entry) + "\n")
                        # A partial monitor exchange is ambiguous. The attempt
                        # stays visible and cannot be retried in this arm.
                        result = "drive-setup-quit-attempted-inconclusive"
                        drive_setup_quit_attempted = True
                        reply = hmp(run, commands)
                        with action_log.open("a") as log:
                            log.write(json.dumps({**entry, "epoch": time.time(),
                                "kind": "hmp-reply", "reply": reply}) + "\n")
                        actions += 1
                        drive_setup_quit_sent = True
                        result = "drive-setup-quit-sent-inconclusive"
                        time.sleep(0.5)
                        checkpoint(f"post-drive-setup-quit-{next_sequence + 1}")
                        print("Inspect Finder foreground and Drive Setup window absence; "
                              "then accept finder-after-drive-setup", flush=True)
                        continue
                    if parts != ["accept", "finder-after-drive-setup"]:
                        raise RuntimeError("finder-after-drive-setup admits frame, "
                                           "arm-drive-setup-quit, quit-drive-setup, "
                                           "accept finder-after-drive-setup, stop")
                if parts[0] == "accept" and len(parts) == 2:
                    if parts[1] != stages[stage] or \
                            last_observed_action != actions or \
                            row_geometry(checkpoints[-1]) != (640, 480):
                        raise RuntimeError("accept needs current stage and post-input frame")
                    if stage > 0 and actions == 0:
                        raise RuntimeError("stage has no input")
                    row = checkpoints[-1]
                    if stage == len(stages) - 1 and not final_click_sent:
                        raise RuntimeError("Start-ready requires one Agree click")
                    if stages[stage] == "finder-after-drive-setup" and \
                            (not drive_setup_quit_sent or
                             time.time() - row["epoch"] > 30):
                        raise RuntimeError("Finder attestation requires Drive Setup Cmd-Q "
                                           "and a fresh QMP frame")
                    if stage == stages.index("initialized"):
                        before = next(x for x in reversed(checkpoints)
                                      if x["stage"] == "init-confirm")
                        delta = installer_blockstats_delta(before["blockstats"],
                                                          row["blockstats"])
                        if delta["install-target"]["wr_bytes"] <= 0:
                            raise RuntimeError("no target writes after initialization")
                    with action_log.open("a") as log:
                        log.write(json.dumps({"epoch": time.time(), "kind": "operator-attestation",
                            "stage": stages[stage], "frame": row["frame"],
                            "visualClassification": "operator, not automated"}) + "\n")
                    if stage == len(stages) - 1:
                        result = "operator-attested-start-ready"
                        if not args.copy_oracle:
                            break
                        start_ready_row = row
                        result = "copy-not-started-inconclusive"
                        phase = "copy-start"
                        actions = 0
                        last_observed_action = -1
                        print("NEXT copy-start: move pointer over Start, frame, arm-start, click-start",
                              flush=True)
                        checkpoint(f"enter-copy-start-{next_sequence + 1}")
                        continue
                    stage += 1
                    actions = 0
                    last_observed_action = -1
                    print(f"NEXT {stages[stage]}; frame before input", flush=True)
                    checkpoint(f"enter-{stages[stage]}")
                    continue
                if row_geometry(checkpoints[-1]) != (640, 480):
                    raise RuntimeError("input requires the calibrated 640x480 guest mode")
                if stage == len(stages) - 1 and phase == "route":
                    # Only one Agree click is admitted. Once it changes the
                    # wizard to Start-ready, further input could start copy.
                    if final_click_sent or parts == ["double"]:
                        raise RuntimeError("no further mouse input after Agree click")
                if actions >= MAX_ACTIONS_PER_STAGE:
                    raise RuntimeError("stage mouse-action bound exhausted")
                commands, fast = input_commands(parts)
                checkpoint(f"pre-action-{next_sequence + 1}")
                entry = {"epoch": time.time(), "kind": "hmp-attempt", "pid": pid,
                         "stage": stages[stage] if phase == "route" else phase,
                         "commands": commands,
                         "preFrame": frames[-1].as_record()}
                with action_log.open("a") as log:
                    log.write(json.dumps(entry) + "\n")
                reply = hmp(run, commands, fast=fast)
                with action_log.open("a") as log:
                    log.write(json.dumps({**entry, "epoch": time.time(),
                        "kind": "hmp-reply", "reply": reply}) + "\n")
                actions += 1
                if stage == len(stages) - 1 and parts == ["click"]:
                    final_click_sent = True
                time.sleep(0.5)
                checkpoint(f"post-action-{next_sequence + 1}")
        finally:
            requests = qmp.sealed_request_record()
            (out / "qmp-requests.json").write_text(json.dumps(requests, indent=2) + "\n")
            (out / "qmp-transcript.json").write_text(json.dumps(qmp.transcript, indent=2) + "\n")
            if guest_pc is not None:
                (out / "guest-pc-samples.json").write_text(
                    json.dumps(guest_pc.samples, indent=2) + "\n")
            try:
                join = verify_qmp_request_reply_frames(requests, qmp.transcript, frames)
            except QmpError as exc:
                if guest_pc is None:
                    raise
                refused_ids = admitted_diagnostic_refusal(exc, guest_pc.samples)
                # The ordinary join verifier intentionally rejects any QMP
                # error. Keep that failure explicit instead of rewriting the
                # authentic reply into a success-shaped one.
                join = None
                diagnostic_qmp_refused = True
                (out / "qmp-frame-join-error.json").write_text(json.dumps({
                    "schema": "qemu-922-qmp-join-error/1", "error": str(exc),
                    "refusedCommandIds": refused_ids,
                }, indent=2) + "\n")
            else:
                (out / "qmp-frame-join.json").write_text(json.dumps(join, indent=2) + "\n")
            result_record = {
                "schema": "qemu-922-visual-route-result/1", "result": result,
                "stage": stages[stage] if phase == "route" else phase,
                "pid": pid, "startToken": token,
                "qmpJoin": join, "operatorVisualOnly": True,
                "copyOracle": args.copy_oracle,
                "automatedStartCommand": False,
                "startClickAttempted": start_click_attempted,
                "startClicked": start_clicked,
                "driveSetupArmFrame": (drive_setup_arm_row["frame"]
                                       if drive_setup_arm_row else None),
                "driveSetupQuitAttempted": drive_setup_quit_attempted,
                "driveSetupQuitSent": drive_setup_quit_sent,
                "startReadyFrame": start_ready_row["frame"] if start_ready_row else None,
                "startArmedFrame": start_arm_row["frame"] if start_arm_row else None,
                "postStartFrame": copy_start_row["frame"] if copy_start_row else None,
                "copyStartedFrame": copy_started_row["frame"] if copy_started_row else None,
                "copyCompletionFrame": copy_complete_row["frame"] if copy_complete_row else None,
                "copyDelta": copy_delta,
            }
            if guest_pc is not None:
                result_record["guestPcDiagnostic"] = {
                    "enabled": True, "samples": len(guest_pc.samples),
                    "sampleFile": "guest-pc-samples.json",
                    "status": ("qmp-refused" if diagnostic_qmp_refused else
                               "monitor-refused" if any(sample["outcome"] == "refused"
                                                        for sample in guest_pc.samples) else
                               "raw-unparsed" if any(sample["outcome"] == "raw-unparsed"
                                                     for sample in guest_pc.samples) else
                               "sampled" if guest_pc.samples else "no-flat-window"),
                    "classifiesGuestWait": False,
                }
            (out / "result.json").write_text(json.dumps(result_record, indent=2) + "\n")
    print(f"RESULT {result}; QEMU rig retains its own timeout and exact-PID quit", flush=True)
    # Both routes have an explicit operator-attested terminal success; keep
    # inconclusive copy states nonzero so automation cannot mistake them for it.
    return result_exit_code(result, diagnostic_qmp_refused=diagnostic_qmp_refused)


def result_exit_code(result: str, *, diagnostic_qmp_refused: bool = False) -> int:
    # Preserve the operator's copy verdict in result.json. A refused QMP
    # diagnostic still prevents an all-success evidence join, so automation
    # sees a nonzero controller exit instead of mistaking that join for PASS.
    if diagnostic_qmp_refused:
        return 4
    return 0 if result in {
        "operator-attested-start-ready", "operator-attested-copy-completed",
    } else 4


if __name__ == "__main__":
    raise SystemExit(main())
