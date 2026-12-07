"""WP3 stage 1 wire decoding and cumulative phase comparisons (#3116)."""
from __future__ import annotations

import json
import re
from dataclasses import dataclass

from .uidump import ProcessCensusRequest


class Refused(RuntimeError):
    """Malformed or foreign evidence, outside the guest verdict."""


class Unmeasured(RuntimeError):
    """An authenticated window did not provide the registered positive controls."""


class Difference(RuntimeError):
    """A live DEC comparison saw unequal values and falsifies removal."""


@dataclass(frozen=True)
class Pair:
    hits: int
    equal: int
    differ: int
    live: str | None
    forge: str | None
    view_changes: int

    @property
    def views(self):
        return self.live, self.forge


@dataclass(frozen=True)
class Phase:
    seq: int
    ordinal: int
    dec: Pair
    rfi: Pair
    irq_arena: int
    irq_other: int
    action: ShutdownAction | None = None


@dataclass(frozen=True)
class ShutdownAction:
    attempt: int
    window: str
    control: str


def shutdown_action(attempt: int, window: str, control: str) -> ShutdownAction:
    if (attempt != 1 or not all(isinstance(value, str) and value != "00000000"
                               and re.fullmatch(r"[0-9a-f]{8}", value) for value in (window, control))):
        raise Refused("shutdown action attempt or target identity invalid")
    return ShutdownAction(attempt, window, control)


def count(raw: dict, key: str) -> int:
    value = raw.get(key)
    if type(value) is not int or not 0 <= value < (1 << 64) - 1:
        raise Refused(f"WP3 {key} missing, saturated or invalid")
    return value


def pair(raw: dict, lane: str) -> Pair:
    row = raw.get(lane)
    if not isinstance(row, dict):
        raise Refused(f"WP3 missing {lane} comparison row")
    views = [row.get(key) for key in ("live", "forge")]
    hits, equal, differ = (count(row, key) for key in ("hits", "equal", "differ"))
    valid_views = all(isinstance(view, str) and re.fullmatch(r"[0-9a-fA-F]{8}", view)
                      for view in views)
    if (hits and not valid_views) or (not hits and views != [None, None]):
        raise Refused(f"WP3 invalid {lane} view identities")
    changes = count(row, "viewChanges")
    if hits != equal + differ or changes > hits:
        raise Refused(f"WP3 inconsistent {lane} cumulative counts")
    return Pair(hits, equal, differ, *(view.lower() if view else None for view in views), changes)


def capture(raw: dict, pid: int, ordinal: int, name: str) -> Phase:
    if raw is None:
        raise Unmeasured(f"{name}: WP3 phase snapshot absent")
    if not isinstance(raw, dict) or type(raw.get("version")) is not int or raw["version"] != 1:
        raise Refused(f"{name}: unsupported WP3 phase schema")
    action = (shutdown_action(count(raw, "actionAttempt"), raw.get("targetWindow"),
                              raw.get("targetControl")) if name == "shutdown-action" else None)
    if raw.get("status") == "unavailable" and isinstance(raw.get("reason"), str):
        raise Unmeasured(f"{name}: observer unavailable ({raw['reason']})")
    if (raw.get("status") != "captured" or count(raw, "pid") != pid
            or count(raw, "shutdownOrdinal") != ordinal or not count(raw, "seq")):
        raise Refused(f"{name}: WP3 phase PID, sequence or shutdown ordinal mismatch")
    return Phase(raw["seq"], ordinal, pair(raw, "dec"), pair(raw, "rfi"),
                 count(raw, "irqArena"), count(raw, "irqOther"), action)


EVENTS = {"ready": 0, "shutdown-request": 1, "shutdown-action": 1, "exit": 1}
PREFIX = "[WP3-PHASE] "


def log_events(log: str, pid: int) -> dict[str, Phase]:
    phases = {}
    seen = []
    unavailable = []
    previous = None
    for line in log.splitlines():
        if not line.startswith("[WP3-PHASE]"):
            continue
        name, _, payload = line.removeprefix(PREFIX).partition(" ")
        if name not in EVENTS or name in seen:
            raise Refused(f"unknown or duplicate WP3 log event {name!r}")
        seen.append(name)
        if seen != [event for event in EVENTS if event in seen]:
            raise Refused("WP3 log event order changed")
        try:
            raw = json.loads(payload, object_pairs_hook=ProcessCensusRequest._object)
        except ValueError as exc:
            raise Refused(f"malformed WP3 log event {name}") from exc
        try:
            reading = capture(raw, pid, EVENTS[name], name)
        except Unmeasured as exc:
            unavailable.append(str(exc))
            continue
        if previous is not None:
            deltas(name, previous, reading)
        require_no_difference(name, reading)
        phases[name] = previous = reading
    if unavailable:
        raise Unmeasured("; ".join(unavailable))
    return phases


def check_live_differences(log: str) -> None:
    """Call only with the authenticated run and arm's own log."""
    # The existing comparator emits only a capped number of examples. A live
    # unequal DEC read is still a counterexample when a later snapshot or
    # shutdown dies. Silence gives no coverage and never certifies a zero.
    pattern = (r"^\[CONTRACT-DIFF\] #[1-9]\d* name=forge\.copy\.ipl_dec "
               r"pc=[0-9a-f]{8} ea=[0-9a-f]{8} off=[0-9a-f]{3} "
               r"served=([0-9a-f]{8}) other=([0-9a-f]{8})$")
    for comparison in re.finditer(pattern, log, re.M):
        served, other = comparison.groups()
        if served != other:
            raise Difference(f"live DEC difference: {comparison.group()}")


def require_no_difference(name: str, phase: Phase) -> None:
    # Cumulative from startup. A difference is evidence even in a window that
    # would be too short to certify equality or that never reaches clean exit.
    if phase.dec.differ:
        raise Difference(f"{name}: DEC differed ({phase.dec.differ} cumulative comparisons)")


def deltas(name: str, start: Phase, end: Phase) -> dict:
    if end.seq <= start.seq:
        raise Refused(f"{name}: WP3 phase sequence did not increase")
    result = {"irq_arena": end.irq_arena - start.irq_arena,
              "irq_other": end.irq_other - start.irq_other}
    for lane in ("dec", "rfi"):
        before, after = getattr(start, lane), getattr(end, lane)
        result[lane] = {key: getattr(after, key) - getattr(before, key)
                        for key in ("hits", "equal", "differ", "view_changes")}
    if (any(value < 0 for value in (result["irq_arena"], result["irq_other"]))
            or any(value < 0 for lane in ("dec", "rfi") for value in result[lane].values())):
        raise Refused(f"{name}: WP3 counter moved backwards")
    # A bad cumulative transition cannot authenticate a new comparison.
    require_no_difference(name, end)
    return result


def window(name: str, start: Phase, end: Phase) -> dict:
    delta = deltas(name, start, end)
    views = {start.dec.views, end.dec.views, start.rfi.views, end.rfi.views}
    live, forge = end.dec.views
    if (len(views) != 1 or live == forge or any(view in (None, "00000000") for view in (live, forge))
            or delta["dec"]["view_changes"] or delta["rfi"]["view_changes"]):
        raise Unmeasured(f"{name}: no common stable live/forge pair")
    if not delta["dec"]["hits"] or not delta["rfi"]["differ"]:
        raise Unmeasured(f"{name}: missing in-window DEC liveness or RFI differing values")
    # Numeric identities correlate the pair across seams. The RFI value delta
    # disproves a vacuous RFI self-read in this window. It cannot certify the
    # backing mapping of a different accessor or a different translation mode.
    return {"live": live, "forge": forge, **delta}
