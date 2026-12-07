"""Mark an e2e launch as a test/harness boot (#3741).

WHY: Ken's 2026-12-04 decision is that test boots default host clipboard sharing OFF while
hands-on `sheep boot` / `make boot` keep the emulator default (sharing ON, like the app).
ss-slot-boot.sh cannot tell the two apart by itself, so every e2e launch that reaches it
passes the explicit `--test-boot` wrapper flag, inserted here. The flag is argv rather than
ambient NS_* environment because the release baseline refuses unrecorded ambient NS_*
controls, and the launch record keeps `test_boot=` as provenance.

Only the slot-wrapper segment is touched:
  sheep boot ... [-- <ss-slot-boot args> [-- <emulator args>]]
  ss-slot-boot.sh <args> [-- <emulator args>]
optionally behind a lock/lease prefix that ends in `--` before the launcher.
`tests/test_harness_boot.py` pins the shapes and that every e2e launch site uses this.
"""
from __future__ import annotations

from pathlib import Path
from typing import Iterable

TEST_BOOT_ARG = "--test-boot"
_LAUNCHERS = ("sheep", "ss-slot-boot.sh")


def mark_test_boot(command: Iterable[str]) -> list[str]:
    """Return ``command`` with ``--test-boot`` in its ss-slot-boot option segment.

    Idempotent. Raises ValueError for a command that is not a `sheep boot` or
    `ss-slot-boot.sh` launch, so a caller cannot believe it marked something it did not.
    """
    cmd = [str(part) for part in command]
    start = next((i for i, part in enumerate(cmd) if Path(part).name in _LAUNCHERS), None)
    if start is None:
        raise ValueError("not a sheep boot / ss-slot-boot.sh launch: " + " ".join(cmd[:3]))
    launcher = Path(cmd[start]).name
    if launcher == "sheep":
        if start + 1 >= len(cmd) or cmd[start + 1] != "boot":
            raise ValueError("only `sheep boot` launches take --test-boot")
        if "--dry-run" in cmd[start:]:
            # A selection query launches nothing; leave its argv exactly as the caller wrote it.
            return cmd
    tail = cmd[start + 1:]
    own = tail[:tail.index("--")] if launcher == "ss-slot-boot.sh" and "--" in tail else tail
    if TEST_BOOT_ARG in own:
        return cmd
    if "--" in tail:
        split = start + 1 + tail.index("--")
        # sheep: the first `--` opens the ss-slot-boot segment, so the flag goes right after it.
        # ss-slot-boot.sh: the first `--` ends its own options, so the flag goes before it.
        cmd.insert(split + 1 if launcher == "sheep" else split, TEST_BOOT_ARG)
    elif launcher == "sheep":
        cmd += ["--", TEST_BOOT_ARG]
    else:
        cmd.append(TEST_BOOT_ARG)
    return cmd
