"""Record whether a boot ran with the JIT dispatch fast path live (#3110, #3175).

WHY (technical): any armed dispatch observer (ns_dispatch_observe.h) makes every inline jump-cache
probe return to the C dispatcher, so the guest boots and passes but does roughly twice the host
work, and nothing in the verdict says so. The emulator prints one `[JIT-FASTPATH] when=exit` line
naming the state and the held observer bits (ppc-jit.cpp; SheepShaver/tools/ss-fastpath.py reads
the same line). Each e2e runner records that line in its evidence and says on stderr when a run
was OFF. WHY (plain): a slowed run must not be mistaken for a speed baseline, and a runner that
arms a costly instrument by default should be visible.

This module is the one copy of that rule; the install, installed-target, `make e2e`
(run_newworld) and WP3 stage-1 runners call it.

What it does NOT establish: it is never a verdict. A LIVE line does not mean no observer was armed
for part of the run (ss-fastpath.py's limits), and None means the binary predates the line or the
process did not reach exit, not that the fast path was live.
"""
from __future__ import annotations

import json
from pathlib import Path
import re
import sys
import tempfile
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from sse2e.session import SlotRunner

EXIT_PREFIX = "[JIT-FASTPATH] when=exit "
_STATE_RE = re.compile(r" state=(?P<state>[A-Z]+) ")
_HELD_RE = re.compile(r" held_now=(?P<now>\S+) held_while_off=(?P<seen>\S+)")


def exit_line(text: str) -> str | None:
    """The last `[JIT-FASTPATH] when=exit` line in a boot log, or None."""
    return next((line for line in reversed(text.splitlines()) if line.startswith(EXIT_PREFIX)),
                None)


def _names(field: str | None) -> list[str]:
    return [] if field in (None, "", "-", "none") else field.split(",")


def receipts(text: str, *, runner: str, expected_off: str | None = None,
             best_effort_warning: bool = False) -> dict:
    """``bootLogReceipts`` fields for one boot log, printing a stderr line when it was OFF.

    ``runner`` names the run in that line. ``expected_off`` is the reason a runner arms an
    observer on purpose (WP3 stage 1 keeps NS_NM_TRACE); it is recorded and printed, and the
    line still goes to stderr, so the cost stays visible. Journey publishers can
    make stderr additive, so an unavailable warning stream cannot lose the receipt."""
    line = exit_line(text)
    state = held = None
    if line is not None:
        found = _STATE_RE.search(line)
        state = found["state"] if found else None
        bits = _HELD_RE.search(line)
        if bits:
            held = []
            for name in _names(bits["seen"]) + _names(bits["now"]):
                if name not in held:
                    held.append(name)
    record = {"jitFastPathLine": line, "jitFastPathState": state, "jitFastPathHeld": held}
    if expected_off is not None:
        record["jitFastPathOffByDesign"] = expected_off
    if state == "OFF":
        why = f" by design ({expected_off})" if expected_off else ""
        try:
            print(f"{runner} JIT fast path was OFF for this run{why}: slower than the product, not "
                  f"a speed baseline. {line[:400]}", file=sys.stderr, flush=True)
        except (OSError, ValueError):
            if not best_effort_warning:
                raise
    return record


def journey_receipts(slot: SlotRunner, *, runner: str) -> dict | None:
    """Collect optional telemetry without changing the app journey's outcome."""
    try:
        log = slot.read_boot_log_for_receipts()
        if log is not None:
            record = receipts(log, runner=runner, best_effort_warning=True)
            if record["jitFastPathLine"] is not None:
                return record
    except Exception:  # noqa: BLE001 -- secondary diagnostics must not override the journey
        pass
    return None


def publish_journey_receipts(artifacts: Path, result: dict, record: dict | None) -> None:
    if record is None:
        return
    try:
        # Stage on the same filesystem. A short write or failed rename leaves
        # the established result (if any) intact, including its verdict.
        with tempfile.TemporaryDirectory(dir=artifacts, prefix=".boot-log-receipts-") as tmp:
            staged = Path(tmp) / "result.json"
            staged.write_text(json.dumps({**result, "bootLogReceipts": record},
                                         indent=2, sort_keys=True) + "\n")
            staged.replace(artifacts / "result.json")
            result["bootLogReceipts"] = record
    except Exception:  # noqa: BLE001 -- secondary diagnostics must not override the journey
        pass
