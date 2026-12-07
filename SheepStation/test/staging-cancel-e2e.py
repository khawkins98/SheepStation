#!/usr/bin/env python3
"""Agent-runnable local acceptance for #1064's cancellation boundary."""
import os
import selectors
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SHEEP = ROOT / "SheepShaver/tools/sheep"


def wait_for_prepare(child: subprocess.Popen[bytes], timeout: float) -> bool:
    """Read progress without letting a silent or partial-line producer defeat the deadline."""
    assert child.stderr is not None
    selector = selectors.DefaultSelector()
    selector.register(child.stderr, selectors.EVENT_READ)
    pending = b""
    deadline = time.monotonic() + timeout
    try:
        while child.poll() is None:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return False
            if not selector.select(remaining):
                return False
            chunk = os.read(child.stderr.fileno(), 65536)
            if not chunk:
                return False
            pending += chunk
            lines = pending.split(b"\n")
            pending = lines.pop()
            if any(b'"phase":"prepare"' in line for line in lines):
                return True
        return b'"phase":"prepare"' in pending
    finally:
        selector.close()


def terminate_owned_group(child: subprocess.Popen[bytes]) -> None:
    if child.poll() is None:
        os.killpg(child.pid, signal.SIGTERM)
    child.wait(timeout=10)


def check_silent_child_timeout() -> None:
    child = subprocess.Popen(
        [sys.executable, "-c", "import time; time.sleep(30)"],
        stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, start_new_session=True,
    )
    started = time.monotonic()
    try:
        if wait_for_prepare(child, 0.25):
            raise SystemExit("FAIL: silent child manufactured prepare progress")
        if time.monotonic() - started > 1.0:
            raise SystemExit("FAIL: silent child exceeded the bounded read deadline")
    finally:
        terminate_owned_group(child)
    if child.poll() is None:
        raise SystemExit("FAIL: silent timeout control did not reap its owned child")

with tempfile.TemporaryDirectory(prefix="newsheep-1064-e2e-") as temp:
    check_silent_child_timeout()
    root = Path(temp)
    source, cache = root / "source", root / "cache"
    source.mkdir(); cache.mkdir()
    # Enough entries to leave observable cleanup work after prepare is emitted, without making
    # source-key hashing consume the very deadline this test is meant to enforce.
    for index in range(100):
        (source / f"file-{index:05}.txt").write_text("acceptance payload\n")
    completed = cache / "already-complete.img"
    completed.write_bytes(b"preserve")
    child = subprocess.Popen(
        [sys.executable, str(SHEEP), "stage", str(source), "--cache-dir", str(cache),
         "--json", "--progress-json"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, start_new_session=True,
    )
    saw_prepare = wait_for_prepare(child, 20)
    if not saw_prepare:
        terminate_owned_group(child)
        raise SystemExit("INCONCLUSIVE: stage did not remain live through prepare")
    terminate_owned_group(child)
    if list(cache.glob("*.partial")):
        raise SystemExit("FAIL: cancellation left an incomplete partial")
    if completed.read_bytes() != b"preserve":
        raise SystemExit("FAIL: cancellation changed a completed cache entry")
    try:
        os.kill(child.pid, 0)
    except ProcessLookupError:
        pass
    else:
        raise SystemExit("FAIL: owned sheep process was not reaped")
    print("PASS: prepare cancellation reaped its process group, cleaned its partial, and preserved completed cache")
