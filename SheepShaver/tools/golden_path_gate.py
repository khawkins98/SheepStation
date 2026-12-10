#!/usr/bin/env python3
"""Run the SheepStation golden journey under SHARED boot admission (#39).

Previously held the exclusive /tmp/ns-boot-lock for the full 10-40 minute
journey, blocking every other headless emulator on the host. Since #39:
  - Guest boots use a shared token in /tmp/ns-boot-flock (NS_BOOT_SHARED_MAX=6).
  - macOS desktop-focus isolation is owned narrowly by /tmp/ns-gui-lock around
    each WebView stage inside run_golden_path.py, so the non-GUI install stage
    never blocks e2e-smoke-tour or other agents' builds/boots.
"""
from __future__ import annotations

import argparse
import os
import signal
import subprocess
import sys
from pathlib import Path

HOST_LEASE = Path(__file__).resolve().with_name("ns-host-lease")
LOCK_REFUSED = 75
SIGNAL_GRACE_SECONDS = 5


def wait_for_child(child: subprocess.Popen, pending_signal) -> int:
    """Wait normally, bounding cancellation so a child ignoring TERM cannot hang."""
    while True:
        try:
            status = child.wait(timeout=0.25)
            observed_signal = pending_signal()
            return 128 + observed_signal if observed_signal is not None else status
        except subprocess.TimeoutExpired:
            observed_signal = pending_signal()
            if observed_signal is None:
                continue
        try:
            child.wait(timeout=SIGNAL_GRACE_SECONDS)
        except subprocess.TimeoutExpired:
            try:
                os.killpg(child.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            child.wait()
        return 128 + observed_signal


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--lock-root",
        type=Path,
        default=None,
        help="override boot flock root (tests)",
    )
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command:
        parser.error("a command is required after --")

    host_wait = os.environ.get("NS_HOST_WAIT", "7200")
    wrapped = [
        str(HOST_LEASE),
        "shared",
        "--wait",
        host_wait,
        "--refuse-rc",
        str(LOCK_REFUSED),
        "--purpose",
        "tools/gates.sh golden: SheepStation multi-lifecycle journey",
        "--",
        *command,
    ]
    env = dict(os.environ)
    if args.lock_root is not None:
        env["NS_BOOT_FLOCK_ROOT"] = str(args.lock_root)
    child = None
    pending_signal = None

    def stop_child(signum, _frame):
        nonlocal pending_signal
        pending_signal = signum
        if child is None:
            return
        try:
            os.killpg(child.pid, signum)
        except ProcessLookupError:
            pass

    previous_handlers = (signal.getsignal(signal.SIGTERM), signal.getsignal(signal.SIGINT))
    signal.signal(signal.SIGTERM, stop_child)
    signal.signal(signal.SIGINT, stop_child)
    try:
        if pending_signal is not None:
            return 128 + pending_signal
        child = subprocess.Popen(wrapped, start_new_session=True, env=env)
        if pending_signal is not None:
            stop_child(pending_signal, None)
        status = wait_for_child(child, lambda: pending_signal)
        if status == LOCK_REFUSED and pending_signal is None:
            print(
                "golden path refused: shared boot pool unavailable within wait bound; "
                "result UNMEASURED",
                file=sys.stderr,
            )
        return status
    finally:
        if child is not None and child.poll() is None:
            try:
                os.killpg(child.pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
            try:
                child.wait(timeout=5)
            except subprocess.TimeoutExpired:
                try:
                    os.killpg(child.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                child.wait()
        signal.signal(signal.SIGTERM, previous_handlers[0])
        signal.signal(signal.SIGINT, previous_handlers[1])


if __name__ == "__main__":
    raise SystemExit(main())
