#!/usr/bin/env python3
"""Hold the EXCLUSIVE boot lock while the multi-lifecycle golden path runs.

Since 2026-11-08 (Ken's host-concurrency decisions 1 and 4) this runs the journey under
`ns-host-lease exclusive --wait 0`: an exclusive hold that already exists is REFUSED at
once (exit 75, UNMEASURED) rather than queued, and running shared boots are DRAINED
(bounded by NS_HOST_WAIT, 7200 s) with no new shared boot admitted meanwhile. Before, this
file made the lock directory by hand: it drained nothing, so up to three shared boots could
run beside the journey, and it wrote no `mode=` line.
"""
from __future__ import annotations

import argparse
import datetime
import os
from pathlib import Path
import signal
import subprocess
import sys

HOST_LEASE = Path(__file__).resolve().with_name("ns-host-lease")
sys.path.insert(0, str(Path(__file__).resolve().parent))
import ns_lease_reclaim  # noqa: E402  (the shared lock-directory reclaim, #3022)
LOCK_REFUSED = 75
SIGNAL_GRACE_SECONDS = 5


def wait_for_child(child: subprocess.Popen, pending_signal) -> int:
    """Wait normally, but bound cancellation so a child ignoring TERM cannot hold the lock forever."""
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
    parser.add_argument("--lock-root", type=Path,
                        default=Path(os.environ.get("NS_BOOT_LOCK_ROOT", "/tmp/ns-boot-lock")))
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command:
        parser.error("a command is required after --")

    expires = datetime.datetime.now().astimezone() + datetime.timedelta(minutes=90)
    host_wait = os.environ.get("NS_HOST_WAIT", "7200")
    # The journey has several bounded guest stages and can exceed the normal six-minute
    # boot cap; the expiry in the purpose helps a human tell a live run from a stale lock.
    wrapped = [str(HOST_LEASE), "exclusive", "--wait", "0", "--drain-wait", host_wait,
               "--refuse-rc", str(LOCK_REFUSED),
               "--purpose", "tools/gates.sh golden: SheepStation multi-lifecycle journey "
                            f"(expires {expires.isoformat(timespec='seconds')})",
               "--", *command]
    env = {**os.environ, "NS_BOOT_LOCK_ROOT": str(args.lock_root)}
    child = None
    pending_signal = None

    def stop_child(signum, _frame):
        nonlocal pending_signal
        pending_signal = signum
        if child is None:
            # Defer signals during Popen until the child's identity is known.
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
            print(f"golden path refused: exclusive boot lock {args.lock_root} is held, or "
                  "shared boots did not drain in time; result UNMEASURED", file=sys.stderr)
        return status
    finally:
        if child is not None and child.poll() is None:
            # Also stop the wrapper if wait or another operation raises.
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
        if child is not None:
            release_if_orphaned(args.lock_root, child.pid)
        signal.signal(signal.SIGTERM, previous_handlers[0])
        signal.signal(signal.SIGINT, previous_handlers[1])


def release_if_orphaned(lock_root: Path, wrapper_pid: int) -> None:
    """Remove the lock only if OUR wrapper owned it and is gone (it was SIGKILLed before
    its own release ran). Any other owner is left for the documented reclaim rules.
    The check and the removal run under the flock ns-boot-lock.sh's own reclaim takes on
    the same directory (#3022), so a reclaim-and-reclaim by another waiter cannot slip in
    between them and lose a new owner's lock."""
    if ns_lease_reclaim.release_orphaned_boot_lock(lock_root, wrapper_pid):
        return
    text = ns_lease_reclaim.read_lease_record(lock_root, "owner")
    if f"pid={wrapper_pid}" in text.split("\n"):
        print(f"golden path: could not release orphaned boot lock {lock_root}: busy, changed owner, "
              "or not removable", file=sys.stderr)


if __name__ == "__main__":
    raise SystemExit(main())
