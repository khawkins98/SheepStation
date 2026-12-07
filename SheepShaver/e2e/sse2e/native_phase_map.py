"""Conservative LEGACY native-address attribution from CPU endpoint copies.

Caller must bind expected_pid and sample times to the exact lease and loaded
binary. This file is not a process-identity witness or an instruction counter.
"""

import time


def sample_clock_ns():
    """Use the producer clock domain explicitly (Darwin monotonic may differ)."""
    return time.clock_gettime_ns(time.CLOCK_MONOTONIC)


def attribute(snapshot, addresses, *, expected_pid, start_epoch, generation,
              sample_start_ns, sample_stop_ns, sample_clock):
    """Return one result per address; refuse incomplete or mismatched coverage.

    Address extents are half-open. Matching endpoint union establishes a block
    owner only. Unseen transient bodies and canonical execution stay UNKNOWN.
    """
    def refuse(reason):
        return {"state": "UNMEASURED", "reason": reason, "addresses": []}

    def integer(value):
        return type(value) is int and value >= 0

    if not all(integer(x) for x in (expected_pid, start_epoch, generation,
                                    sample_start_ns, sample_stop_ns)):
        return refuse("invalid caller metadata")
    if sample_stop_ns < sample_start_ns:
        return refuse("reversed sample window")
    if sample_clock != "CLOCK_MONOTONIC":
        return refuse("sample clock domain mismatch")
    if not isinstance(snapshot, dict):
        return refuse("missing snapshot")
    if (type(snapshot.get("schema")) is not int or snapshot.get("schema") != 1 or snapshot.get("pid") != expected_pid
            or snapshot.get("clock") != "CLOCK_MONOTONIC"
            or snapshot.get("boundary") != "rpc"
            or snapshot.get("state") != "frozen"
            or snapshot.get("coverage") != "legacy-live-endpoint-union"
            or snapshot.get("dumpRequestedEpoch") != start_epoch + 1
            or snapshot.get("dumpAppliedEpoch") != start_epoch + 1
            or snapshot.get("dumpPhaseState") != 2):
        return refuse("identity, schema or phase mismatch")
    if not all(integer(snapshot.get(k)) for k in ("pid", "dumpRequestedEpoch", "dumpAppliedEpoch", "dumpPhaseState")):
        return refuse("invalid identity or mailbox metadata")
    capacity = snapshot.get("capacity")
    if not integer(capacity) or not capacity:
        return refuse("invalid capacity")
    owners = set()
    times = []
    threads = []
    arenas = []
    for name, epoch in (("start", start_epoch), ("stop", start_epoch + 1)):
        e = snapshot.get(name)
        if not isinstance(e, dict):
            return refuse("missing endpoint")
        if (e.get("threadValid") is not True or e.get("captured") is not True or e.get("clockValid") is not True
                or e.get("poolLive") is not True or e.get("overflow") is not False
                or e.get("invalid") != 0):
            return refuse("endpoint is incomplete, invalid or overflowed")
        if not all(integer(e.get(k)) for k in ("epoch", "cpuCaptureEpoch", "requestedEpoch", "generationBefore", "generationAfter", "liveCount")):
            return refuse("invalid numeric endpoint metadata")
        if any(e.get(k) != epoch for k in ("epoch", "cpuCaptureEpoch", "requestedEpoch")):
            return refuse("endpoint epoch mismatch")
        # ACK follows the CPU callback. Its previously published value is
        # recorded honestly; a STOP must observe the completed START ACK.
        applied = e.get("observedAppliedEpoch")
        if not integer(applied) or applied != epoch - 1:
            return refuse("previous applied epoch mismatch")
        if any(e.get(k) != generation for k in ("generationBefore", "generationAfter")):
            return refuse("generation changed or mismatched")
        begin, end = e.get("captureBeginNs"), e.get("captureEndNs")
        thread = e.get("cpuThreadId")
        if not all(integer(v) for v in (begin, end, thread)) or end < begin or not thread:
            return refuse("invalid endpoint clock or CPU thread")
        times.append((begin, end))
        threads.append(thread)
        base, arena_end, cursor = (e.get(k) for k in ("arenaBase", "arenaEnd", "writeCursor"))
        if (not all(integer(n) for n in (base, arena_end, cursor)) or not base
                or not (base <= cursor <= arena_end and base < arena_end)
                or (base | arena_end | cursor) & 3 or e.get("maxBlockInsns") != 512):
            return refuse("invalid captured arena or production instruction bound")
        arenas.append((base, arena_end, cursor))
        rows = e.get("rows")
        if not isinstance(rows, list) or e.get("liveCount") != len(rows) or len(rows) > capacity:
            return refuse("invalid row count")
        counts = [e.get(k) for k in ("examined", "excluded", "invalid")]
        if not all(integer(n) for n in counts) or counts[0] != len(rows) + counts[1] + counts[2]:
            return refuse("invalid examined count")
        for r in rows:
            if not isinstance(r, dict):
                return refuse("invalid owner row")
            v = tuple(r.get(k) for k in ("start", "end", "guestPc", "nInsns"))
            if (not all(integer(n) for n in v) or not v[0] or v[1] <= v[0]
                    or v[2] > 0xffffffff or not v[3] or v[3] > 512
                    or v[0] < base or v[1] > cursor or (v[0] | v[1] | v[2]) & 3):
                return refuse("invalid owner extent")
            owners.add(v)
    if arenas[0][:2] != arenas[1][:2] or arenas[1][2] < arenas[0][2]:
        return refuse("arena changed or write cursor rewound")
    if threads[0] != threads[1]:
        return refuse("CPU capture thread changed")
    if not (times[0][1] <= sample_start_ns <= sample_stop_ns <= times[1][0]):
        return refuse("sample window is outside captured endpoints")
    results = []
    for address in addresses:
        if not integer(address):
            return refuse("invalid sample address")
        matches = [o for o in owners if o[0] <= address < o[1]]
        if len(matches) == 1:
            a, b, pc, n = matches[0]
            results.append({"address": address, "state": "MAPPED", "guestPc": pc,
                            "nInsns": n, "nativeStart": a, "nativeEnd": b})
        else:
            results.append({"address": address, "state": "UNKNOWN",
                            "reason": "ambiguous ownership" if matches else "absent endpoint owner"})
    return {"state": "MEASURED", "coverage": "legacy-live-endpoint-union", "addresses": results}
