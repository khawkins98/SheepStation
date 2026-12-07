#!/usr/bin/env python3
"""Run and validate a bounded external-control evidence packet (#1506)."""

import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import time

SCHEMA = 1


def utc_now():
    return datetime.datetime.now(datetime.timezone.utc).isoformat().replace("+00:00", "Z")


def sha256(path):
    digest = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def atomic_json(path, value):
    path = Path(path)
    fd, temporary = tempfile.mkstemp(prefix=".manifest-", dir=path.parent)
    with os.fdopen(fd, "w") as stream:
        json.dump(value, stream, indent=2, sort_keys=True)
        stream.write("\n")
    os.replace(temporary, path)


def git(root, *args):
    return subprocess.check_output(
        ["git", "-C", str(root), *args], stderr=subprocess.PIPE
    )


def source_snapshot(root, source_paths, packet=None):
    diff = git(root, "diff", "--binary", "HEAD", "--")
    snapshot = {
        "head": git(root, "rev-parse", "HEAD").decode().strip(),
        "tree": git(root, "rev-parse", "HEAD^{tree}").decode().strip(),
        "status": git(root, "status", "--porcelain=v1").decode().splitlines(),
        "diff_sha256": hashlib.sha256(diff).hexdigest(),
        "inputs": [],
        "scope": "tracked Git state plus explicitly named input files; hashes do not attest compiler inputs or loaded code",
    }
    if packet is not None:
        diff_path = packet / "source.diff"
        diff_path.write_bytes(diff)
    for raw in source_paths:
        candidate = (root / raw).resolve()
        try:
            relative = candidate.relative_to(root)
        except ValueError as error:
            raise ValueError(f"source input escapes checkout: {raw}") from error
        if not candidate.is_file():
            raise ValueError(f"source input is not a file: {raw}")
        item = {"path": str(relative), "sha256": sha256(candidate)}
        if packet is not None:
            saved = packet / "source-inputs" / relative
            saved.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(candidate, saved)
            item["retained"] = str(saved.relative_to(packet))
        snapshot["inputs"].append(item)
    return snapshot


def file_observation(path):
    path = Path(path)
    if not path.is_file():
        return {"status": "UNMEASURED", "path": str(path), "reason": "file missing"}
    return {
        "status": "MEASURED",
        "path": str(path.resolve()),
        "sha256": sha256(path),
        "scope": "file observation only; it does not prove which source was compiled or loaded",
    }


def parse_argv(text, name):
    value = json.loads(text)
    if not isinstance(value, list) or not value or not all(isinstance(v, str) for v in value):
        raise ValueError(f"{name} must be a nonempty JSON string array")
    return value


def artifact(packet, path):
    path = Path(path)
    return {"path": str(path.relative_to(packet)), "sha256": sha256(path), "bytes": path.stat().st_size}


def stop_process_group(process):
    """Boundedly stop our phase's process group and reap its direct child."""
    if process is None:
        return
    pgid = process.pid
    def group_exists():
        try:
            os.killpg(pgid, 0)
            return True
        except ProcessLookupError:
            return False
    try:
        os.killpg(pgid, signal.SIGTERM)
    except ProcessLookupError:
        pass
    deadline = time.monotonic() + 2
    while group_exists() and time.monotonic() < deadline:
        time.sleep(0.02)
    if group_exists():
        try:
            os.killpg(pgid, signal.SIGKILL)
        except ProcessLookupError:
            pass
    if process.poll() is None:
        process.wait()


def run_phase(name, argv, cwd, packet, binary, active):
    stdout_path = packet / f"{name}.stdout"
    stderr_path = packet / f"{name}.stderr"
    started = utc_now()
    before = file_observation(binary) if binary else {"status": "N/A", "reason": "no binary named"}
    with stdout_path.open("wb") as stdout, stderr_path.open("wb") as stderr:
        process = subprocess.Popen(argv, cwd=cwd, stdout=stdout, stderr=stderr,
                                   start_new_session=True)
        active["process"] = process
        returncode = process.wait()
        active["process"] = None
    return {
        "name": name,
        "argv": argv,
        "cwd": str(cwd),
        "started_utc": started,
        "finished_utc": utc_now(),
        "exit_status": returncode,
        "binary_before": before,
        "binary_after": file_observation(binary) if binary else {"status": "N/A", "reason": "no binary named"},
        "stdout": artifact(packet, stdout_path),
        "stderr": artifact(packet, stderr_path),
    }


def same_source(before, after):
    def stable(view):
        result = {key: view[key] for key in ("head", "tree", "status", "diff_sha256")}
        result["inputs"] = [{"path": item["path"], "sha256": item["sha256"]}
                            for item in view["inputs"]]
        return result
    return stable(before) == stable(after)


def command_run(args):
    root = Path(args.root).resolve()
    packet = Path(args.output).resolve()
    if packet.exists() and any(packet.iterdir()):
        raise ValueError(f"output directory is not empty: {packet}")
    packet.mkdir(parents=True, exist_ok=True)
    manifest_path = packet / "manifest.json"
    build_argv = parse_argv(args.build_argv, "--build-argv") if args.build_argv else None
    run_argv = parse_argv(args.run_argv, "--run-argv")
    binary = (root / args.binary).resolve() if args.binary else None
    manifest = {
        "schema_version": SCHEMA,
        "complete": False,
        "status": "RUNNING",
        "started_utc": utc_now(),
        "checkout": str(root),
        "source_before": source_snapshot(root, args.source, packet),
        "expected_control_outcome": ({"run_exit_status": args.expected_run_exit, "role": "caller expectation only; not a scientific verdict"}
                                     if args.expected_run_exit is not None else None),
        "phases": [],
        "attestation_limit": "Hashes attest retained and observed files only; they do not prove compiler inputs, reproducibility, or loaded source.",
    }
    manifest["artifacts"] = [artifact(packet, packet / "source.diff")]
    for item in manifest["source_before"]["inputs"]:
        manifest["artifacts"].append(artifact(packet, packet / item["retained"]))
    atomic_json(manifest_path, manifest)
    interrupted = False
    active = {"process": None}
    old_handlers = {}
    def interrupt(signum, _frame):
        nonlocal interrupted
        interrupted = True
        process = active["process"]
        if process is not None and process.poll() is None:
            try:
                os.killpg(process.pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
        raise KeyboardInterrupt
    for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        old_handlers[sig] = signal.signal(sig, interrupt)
    try:
        if build_argv:
            phase = run_phase("build", build_argv, root, packet, binary, active)
            manifest["phases"].append(phase)
            manifest["artifacts"].extend([phase["stdout"], phase["stderr"]])
            atomic_json(manifest_path, manifest)
            if phase["exit_status"] != 0:
                manifest["status"] = "INCOMPLETE"
                manifest["reason"] = "build phase did not complete successfully; run phase was not executed"
        if manifest["status"] == "RUNNING":
            phase = run_phase("run", run_argv, root, packet, binary, active)
            manifest["phases"].append(phase)
            manifest["artifacts"].extend([phase["stdout"], phase["stderr"]])
            if args.expected_run_exit is not None:
                manifest["expected_control_outcome"]["observed_match"] = phase["exit_status"] == args.expected_run_exit
            manifest["status"] = "RECORDED"
        manifest["source_after"] = source_snapshot(root, args.source)
        manifest["source_unchanged"] = same_source(manifest["source_before"], manifest["source_after"])
        if not manifest["source_unchanged"]:
            manifest["status"] = "INCOMPLETE"
            manifest["reason"] = "source changed while the experiment ran"
        manifest["complete"] = manifest["status"] == "RECORDED"
    except KeyboardInterrupt:
        stop_process_group(active["process"])
        active["process"] = None
        manifest["status"] = "INTERRUPTED"
        manifest["reason"] = "runner interrupted; child outcome may be unavailable"
        manifest["complete"] = False
    finally:
        for sig, handler in old_handlers.items():
            signal.signal(sig, handler)
        manifest["finished_utc"] = utc_now()
        atomic_json(manifest_path, manifest)
    print(manifest_path)
    return 130 if interrupted else (0 if manifest["complete"] else 2)


def command_validate(args):
    packet = Path(args.packet).resolve()
    errors = []
    try:
        manifest = json.loads((packet / "manifest.json").read_text())
    except (OSError, json.JSONDecodeError) as error:
        print(f"INVALID: cannot read manifest: {error}", file=sys.stderr)
        return 1
    if manifest.get("schema_version") != SCHEMA:
        errors.append("unsupported schema version")
    if not manifest.get("complete") or manifest.get("status") != "RECORDED":
        errors.append("packet is incomplete")
    phases = manifest.get("phases", [])
    if [p.get("name") for p in phases] not in (["run"], ["build", "run"]):
        errors.append("phase sequence is incomplete or malformed")
    artifacts = manifest.get("artifacts", [])
    artifact_by_path = {}
    for entry in artifacts:
        if entry.get("path") in artifact_by_path:
            errors.append(f"duplicate artifact descriptor: {entry.get('path')}")
        artifact_by_path[entry.get("path")] = entry
        path = packet / entry.get("path", "")
        if not path.is_file() or sha256(path) != entry.get("sha256") or path.stat().st_size != entry.get("bytes"):
            errors.append(f"artifact mismatch: {entry.get('path')}")
    before, after = manifest.get("source_before"), manifest.get("source_after")
    if not before or not after or not manifest.get("source_unchanged") or not same_source(before, after):
        errors.append("source identity is missing, drifted, or inconsistent")
    elif sha256(packet / "source.diff") != before.get("diff_sha256"):
        errors.append("retained diff does not match recorded source identity")
    if before:
        for item in before.get("inputs", []):
            retained = packet / item.get("retained", "")
            if not retained.is_file() or sha256(retained) != item.get("sha256"):
                errors.append(f"retained source input mismatch: {item.get('path')}")
    for phase in phases:
        if not isinstance(phase.get("argv"), list) or phase.get("exit_status") is None:
            errors.append(f"{phase.get('name', 'unknown')} command/status missing")
        for stream_name in ("stdout", "stderr"):
            descriptor = phase.get(stream_name)
            if not isinstance(descriptor, dict):
                errors.append(f"{phase.get('name', 'unknown')} {stream_name} descriptor missing")
            elif artifact_by_path.get(descriptor.get("path")) != descriptor:
                errors.append(f"{phase.get('name', 'unknown')} {stream_name} does not join artifact list")
    required_paths = {"source.diff"}
    if before:
        required_paths.update(item.get("retained") for item in before.get("inputs", []))
    required_paths.update(phase.get(stream, {}).get("path") for phase in phases
                          for stream in ("stdout", "stderr"))
    if None in required_paths or not required_paths.issubset(artifact_by_path):
        errors.append("required source or phase artifacts are absent")
    if len(phases) == 2 and phases[0].get("binary_after") != phases[1].get("binary_before"):
        errors.append("binary observation does not join build to run")
    if errors:
        for error in errors:
            print(f"INVALID: {error}", file=sys.stderr)
        return 1
    print("VALID: packet files and recorded identities are internally consistent; scientific outcome not adjudicated")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="operation", required=True)
    run = sub.add_parser("run")
    run.add_argument("--output", required=True)
    run.add_argument("--root", default=".")
    run.add_argument("--source", action="append", default=[])
    run.add_argument("--binary")
    run.add_argument("--build-argv", help="JSON string array; omitted when there is no build phase")
    run.add_argument("--run-argv", required=True, help="JSON string array")
    run.add_argument("--expected-run-exit", type=int)
    validate = sub.add_parser("validate")
    validate.add_argument("packet")
    args = parser.parse_args()
    try:
        return command_run(args) if args.operation == "run" else command_validate(args)
    except (OSError, ValueError, subprocess.CalledProcessError, json.JSONDecodeError) as error:
        print(f"external-control-receipt: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
