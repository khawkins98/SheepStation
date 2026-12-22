#!/usr/bin/env python3
"""Pointer transport differential: does each delivery path move the guest cursor?

#1128 was found by hand because the RELATIVE transport had no test route. VNC carries
only absolute targets, so `--verify-pointer` (#974) exercises the arm that already works
and would never have caught a frozen grabbed pointer. This drives both arms on ONE boot
and reports them separately.

    arm B  relative deltas via RPC_METHOD_MOUSE_MOTION_REL, in relative mode
    arm A  absolute targets over VNC -- the in-run positive control

Three hard-won rules are encoded here, each of which produced a wrong answer first:

1. **Order: relative FIRST.** The cursor census is a cumulative min/max over the whole
   run. Running the absolute sweep first moves the cursor, after which nothing can be
   attributed to the relative arm -- the census reads MOVED either way.
2. **The sweep must not be net-zero.** A pattern that alternates direction sums to zero
   displacement; the cursor jiggles and returns, and the census reads ~19 px of travel no
   matter how healthy the transport is. Every leg drives one direction.
3. **Grab is not relative mode.** A grab needs a window, so a headless run stays absolute
   unless RPC_METHOD_MOUSE_REL_MODE is used. `[input] mouse capture=ON source=rpc` proves
   a capture was REQUESTED, not that the relative transport is live.

Delivery proof for arm B is the RPC ACK count: an ACK means the handler ran
HostMouseMoved. The `[MOTION]` grabbed-path counter cannot serve here -- it classifies by
SDL's own `mouse_grabbed` state and this injection enters downstream of it, so it reports
"no grabbed-path motion recorded" even on a fully delivered sweep.
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
SHEEP = SHEEPSHAVER / "tools" / "sheep"
sys.path.insert(0, str(HERE))

from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import fast_path, session  # noqa: E402
from sse2e.rpc import RpcClient, socket_path_from_log  # noqa: E402

RPC_MOUSE_GRAB = 13
RPC_MOUSE_MOTION_REL = 38
RPC_MOUSE_REL_MODE = 39

CENSUS_RE = re.compile(
    r"\[CURSOR-LM\] samples=\d+.*?MTemp x=\[(-?\d+)\.\.(-?\d+)\] y=\[(-?\d+)\.\.(-?\d+)\] "
    r"(MOVED|FROZEN)")
# Well past the emulator's 64 px CLM_MOVED_SPAN, so a boot settle cannot be mistaken for it.
RELATIVE_LEG = (45, 30)
RELATIVE_LEGS = 48
ABSOLUTE_TARGETS = ((120, 90), (500, 120), (300, 300), (80, 380))


def census_span(text: str) -> tuple[int, int, str] | None:
    """Widest MTemp span and verdict from the LAST census line in `text`.

    Last, never first: the tracer prints a RUNNING census and its early samples read
    FROZEN by construction, so reading the first one condemns every healthy run.
    """
    found = CENSUS_RE.findall(text)
    if not found:
        return None
    x0, x1, y0, y1, verdict = found[-1]
    return (int(x1) - int(x0), int(y1) - int(y0), verdict)


def arm_moved(before: tuple[int, int, str] | None,
              after: tuple[int, int, str] | None, floor: int = 64) -> bool:
    """Did the cursor's travel GROW across this arm, by more than a boot settle?

    Comparing spans rather than reading the verdict is what makes an arm attributable:
    the verdict is cumulative, so once any arm has moved the cursor every later reading
    says MOVED regardless of what that later arm did.

    **Only valid for the FIRST arm.** Growth saturates: once an arm has swept the whole
    screen, no later arm can widen the span, and this returns False for a perfectly
    healthy transport. Measured -- the first version reported "ABSOLUTE DID NOT move the
    guest" after the relative arm had already covered 533x360. Judge later arms with
    their own instrument (see `absolute_arm_reach`).
    """
    if after is None:
        return False
    if before is None:
        return after[2] == "MOVED"
    return (after[0] - before[0]) > floor or (after[1] - before[1]) > floor


ABSOLUTE_REACH_RE = re.compile(
    r"\[MOTION\] absolute path: sent \S+ \S+ -> guest cursor reached "
    r"x=\[(-?\d+)\.\.(-?\d+)\] y=\[(-?\d+)\.\.(-?\d+)\] over (\d+) valid samples")


def absolute_arm_reach(text: str, floor: int = 64) -> tuple[bool, str]:
    """Judge the ABSOLUTE arm from its own per-arm summary, not the cumulative census.

    The emulator reports what the guest cursor actually reached while absolute motion was
    being delivered, which is arm-specific and therefore survives a saturated census. The
    starved wording ("guest cursor NEVER OBSERVED (0 valid samples...)") is a distinct
    outcome and must not be read as a mere zero span.
    """
    if "NEVER OBSERVED" in text:
        return (False, "the guest-cursor feed never published (0 valid samples)")
    m = ABSOLUTE_REACH_RE.search(text)
    if m is None:
        return (False, "no absolute-path summary in the log")
    span_x = int(m.group(2)) - int(m.group(1))
    span_y = int(m.group(4)) - int(m.group(3))
    samples = int(m.group(5))
    if samples <= 0:
        return (False, "absolute summary reported 0 valid samples")
    ok = span_x > floor or span_y > floor
    return (ok, f"guest cursor reached x-span {span_x}, y-span {span_y} over {samples} samples")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--profile", default="newworld-e2e-v0213-904")
    ap.add_argument("--timeout", type=int, default=260)
    ap.add_argument("--artifact", type=Path)
    args = ap.parse_args()

    out = args.artifact or (HERE / "artifacts" / "pointer-transport.log")
    out.parent.mkdir(parents=True, exist_ok=True)
    cmd = [str(SHEEP), "boot", "--profile", args.profile, "--timeout", str(args.timeout),
           "--env", "NS_M18_CURSOR_LOWMEM_TRACE=1", "--env", "NS_INPUT_MOTION_TRACE=1"]
    console_env: dict[str, str] = {}
    session.apply_console_transport_env(console_env)
    for k, v in console_env.items():
        cmd += ["--env", f"{k}={v}"]
    with out.open("w") as fh:
        proc = subprocess.Popen(mark_test_boot(cmd), cwd=REPO, stdout=fh, stderr=subprocess.STDOUT)

    boot_log = port = None
    deadline = time.monotonic() + 120
    while time.monotonic() < deadline and (boot_log is None or port is None):
        text = out.read_text(errors="replace")
        if port is None:
            m = re.search(r"assigned per-slot port (\d+)", text)
            if m:
                port = int(m.group(1))
        if boot_log is None:
            m = re.search(r"→ (\S+/boot\.log)", text)
            if m:
                boot_log = Path(m.group(1))
        time.sleep(1)
    if boot_log is None or port is None:
        proc.terminate()
        print(f"INCONCLUSIVE: launch produced no slot boot log (log={boot_log} port={port})")
        return 4

    deadline = time.monotonic() + args.timeout
    while time.monotonic() < deadline:
        t = boot_log.read_text(errors="replace")
        if "[READY] desktop settled" in t:
            break
        if "EXC-NK] FATAL" in t:
            proc.terminate()
            print("INCONCLUSIVE: pre-S2b fatal abort; this run measured nothing")
            return 4
        time.sleep(2)
    else:
        proc.terminate()
        print("INCONCLUSIVE: never reached a settled Finder")
        return 4
    time.sleep(3)

    def census() -> tuple[int, int, str] | None:
        return census_span(boot_log.read_text(errors="replace"))

    baseline = census()

    sock = socket_path_from_log(boot_log.read_text(errors="replace"))
    if sock is None:
        proc.terminate()
        print("INCONCLUSIVE: no RPC endpoint announced")
        return 4
    rpc = RpcClient.connect(sock)
    rpc.invoke_int32(RPC_MOUSE_GRAB, 1)
    rpc.invoke_int32(RPC_MOUSE_REL_MODE, 1)
    time.sleep(1.0)
    acked = 0
    for index in range(RELATIVE_LEGS):
        try:
            rpc.invoke_int32_pair(RPC_MOUSE_MOTION_REL, *RELATIVE_LEG)
            acked += 1
        except Exception as exc:  # noqa: BLE001 -- a partial sweep is data
            print(f"arm B inject failed at {index}: {exc}")
            break
        if index % 4 == 3:
            time.sleep(0.12)
    time.sleep(4)
    after_b = census()

    rpc.invoke_int32(RPC_MOUSE_REL_MODE, 0)
    rpc.invoke_int32(RPC_MOUSE_GRAB, 0)
    time.sleep(1.0)
    vnc = session.open_console_for_log(boot_log, legacy_port=port)
    delivered_a = 0
    for (x, y) in ABSOLUTE_TARGETS:
        try:
            vnc.move(x, y, settle=0.8)
            delivered_a += 1
        except Exception as exc:  # noqa: BLE001
            print(f"arm A inject failed at {(x, y)}: {exc}")
    vnc.close()
    time.sleep(4)
    after_a = census()

    proc.wait(timeout=args.timeout + 120)

    final_text = boot_log.read_text(errors="replace")
    fast_path.receipts(final_text, runner="pointer-transport")
    relative_ok = arm_moved(baseline, after_b)
    absolute_ok, absolute_note = absolute_arm_reach(final_text)
    print(f"\nbaseline      : {baseline}")
    print(f"after arm B   : {after_b}   (relative, {acked}/{RELATIVE_LEGS} ACKed)")
    print(f"after arm A   : {after_a}   (absolute, {delivered_a}/{len(ABSOLUTE_TARGETS)})")
    print(f"\nRELATIVE transport: {'MOVES the guest' if relative_ok else 'DID NOT move the guest'}")
    print(f"ABSOLUTE transport: {'MOVES the guest' if absolute_ok else 'DID NOT move the guest'}"
          f"  [{absolute_note}]")

    if acked < RELATIVE_LEGS // 2:
        print("INCONCLUSIVE: too little of the relative sweep was delivered to judge it")
        return 4
    if not relative_ok:
        print("FAIL: delivered relative motion did not move the guest cursor (#1128)")
        return 3
    if not absolute_ok:
        print("FAIL: absolute control did not move the guest cursor -- the control is void, "
              "so the relative PASS above cannot be trusted either")
        return 3
    print("PASS: both transports move the guest cursor")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
