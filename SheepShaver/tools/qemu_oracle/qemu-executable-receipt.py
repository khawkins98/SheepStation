#!/usr/bin/env python3
"""Record a prelaunch file observation, not proof of the eventual mapped image."""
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

VERSION_TIMEOUT = 10


def observe(requested, args):
    found = shutil.which(requested)
    # Explicit paths can name readable but non-executable files; retain their
    # bytes without pretending that a successful hash certifies launchability.
    candidate = found or (requested if os.path.dirname(requested) else None)
    resolved = os.path.realpath(candidate) if candidate and os.path.exists(candidate) else None
    launch = resolved or requested
    record = {
        "schema": "qemu-rig-executable/1", "record_phase": "pre-launch",
        "observed_at_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "requested_path": requested, "resolved_path": resolved,
        "resolution_status": "AVAILABLE" if resolved else "UNAVAILABLE",
        "executable": bool(resolved and os.access(resolved, os.X_OK) and os.path.isfile(resolved)),
        "argv": [launch, *args],
        "sha256": None, "sha256_status": "UNAVAILABLE", "sha256_error": None,
        "version": {"status": "UNAVAILABLE", "argv": [launch, "--version"],
                    "stdout": "", "stderr": "", "returncode": None,
                    "timeout_seconds": VERSION_TIMEOUT, "timed_out": False, "error": None},
        "limits": "Prelaunch path/file observation only; no protection against replacement during launch. Receipt presence does not establish launch or successful execution. Historical receipts remain unknown.",
    }
    try:
        if resolved is None:
            raise FileNotFoundError("executable path could not be resolved")
        digest = hashlib.sha256()
        with open(resolved, "rb") as source:
            for block in iter(lambda: source.read(1024 * 1024), b""):
                digest.update(block)
        record.update(sha256=digest.hexdigest(), sha256_status="AVAILABLE")
    except OSError as exc:
        record["sha256_error"] = str(exc)
    version = record["version"]
    try:
        process = subprocess.Popen(version["argv"], stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE, start_new_session=True)
        try:
            stdout, stderr = process.communicate(timeout=VERSION_TIMEOUT)
        except subprocess.TimeoutExpired:
            # This is our own version-query group, never an emulator guest.
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            stdout, stderr = process.communicate()
            version.update(timed_out=True, error="version command timed out")
        version.update(stdout=stdout.decode("utf-8", "replace"),
                       stderr=stderr.decode("utf-8", "replace"), returncode=process.returncode)
        if not version["timed_out"] and process.returncode == 0 and version["stdout"].strip():
            version["status"] = "AVAILABLE"
        elif not version["timed_out"]:
            version["error"] = "nonzero exit" if process.returncode else "empty stdout"
    except OSError as exc:
        version["error"] = str(exc)
    record["identity_status"] = "AVAILABLE" if (
        record["resolution_status"] == record["sha256_status"] == version["status"] == "AVAILABLE"
        and record["executable"]) else "UNAVAILABLE"
    return record


def write_receipt(path, record):
    # A partial/missing receipt cannot authorize the shell to launch. Publish a
    # complete JSON document atomically, and propagate any write/rename failure.
    path = Path(path)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent,
                                         prefix=path.name + ".", delete=False) as output:
            temporary = output.name
            json.dump(record, output, indent=2)
            output.write("\n")
        os.replace(temporary, path)
    finally:
        if temporary and os.path.exists(temporary):
            os.unlink(temporary)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True)
    parser.add_argument("--requested", required=True)
    parser.add_argument("argv", nargs=argparse.REMAINDER)
    options = parser.parse_args()
    args = options.argv[1:] if options.argv[:1] == ["--"] else options.argv
    record = observe(options.requested, args)
    try:
        write_receipt(options.out, record)
    except OSError as exc:
        print(f"QEMU executable receipt could not be written: {exc}", file=sys.stderr)
        return 1
    if record["identity_status"] != "AVAILABLE":
        print(f"QEMU executable identity UNAVAILABLE; see {options.out}", file=sys.stderr)
    print(record["argv"][0])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
