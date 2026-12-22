#!/usr/bin/env python3
"""Is the shutdown failure Power-key-specific, or has ALL input stopped being serviced?

#1126 fails ~1 run in 3: the Power key is delivered, the guest is alive, and no Shut Down dialog
appears. #1128 is a sibling where the pointer freezes interactively. Whether they are one defect
or two turns on a question no run has yet asked:

    at the moment the shutdown fails, does OTHER input still reach the guest?

This sweeps the pointer immediately BEFORE requesting shutdown and, if the dialog does not appear,
again eight seconds AFTER the request on the same boot.  The second census is the discriminator:
the first only proves input was healthy before the wall began.

    post-pointer MOVED  + shutdown FAILED  -> Power-key-specific; keep #1126/#1128 separate
    post-pointer FROZEN + shutdown FAILED  -> shared input/event-service failure remains plausible
    both fine                         -> this run simply passed; no information

Deliberately NOT reusing run_newworld.py: its --verify-pointer sweep happens right after [READY],
long before the shutdown request, so it cannot answer this. The sweep has to sit in the gap.
"""
from __future__ import annotations

import os
import re
import signal
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
SP = HERE / "artifacts" / "input-at-failure"
SP.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(HERE))

from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import fast_path, session  # noqa: E402
from sse2e.rpc import RpcClient, RpcError, socket_path_from_log  # noqa: E402

REACH = re.compile(r"\[MOTION\] absolute path: sent .*?(\d+) valid samples")
REACH_SPAN = re.compile(r"guest cursor reached x=\[(-?\d+)\.\.(-?\d+)\] y=\[(-?\d+)\.\.(-?\d+)\]")
CENSUS = re.compile(r"MTemp x=\[(-?\d+)\.\.(-?\d+)\] y=\[(-?\d+)\.\.(-?\d+)\] (MOVED|FROZEN)")
SWEEP = ((120, 90), (500, 120), (300, 320), (80, 380), (520, 340))
RPC_INPUT_TRACE_PHASE = 40
RPC_INPUT_CURSOR_POINT = 41
CURSOR_PATH_REACH = (
    "0x5000fc84;0x5000fd00;0x5000fd0a;"
    "0x5009da22;0x5009ea72;0x5009e978"
)


def span(text):
    f = CENSUS.findall(text)
    if not f:
        return None
    x0, x1, y0, y1, v = f[-1]          # LAST, never first: the census is a running print
    return (int(x1) - int(x0), int(y1) - int(y0), v)


def cursor_point(sock: Path) -> tuple[int, int] | None:
    """Read the current EMU-view MTemp point, not its saturating run-wide span."""
    try:
        with RpcClient.connect(sock) as rpc:
            value = rpc.invoke_get_string(RPC_INPUT_CURSOR_POINT)
    except RpcError:
        # A successful shutdown can remove the endpoint between the modal check
        # and this observer read; absence is not evidence that the pointer froze.
        return None
    m = re.fullmatch(r"(-?\d+),(-?\d+)", value)
    return (int(m.group(1)), int(m.group(2))) if m else None


def point_moved(before: tuple[int, int], after: tuple[int, int]) -> bool:
    """Classify one arm from exact endpoints; cumulative run bounds can saturate."""
    return (abs(after[0] - before[0]) > 32 or
            abs(after[1] - before[1]) > 32)


def chain_break_error(text: str) -> str | None:
    """Reject a treatment run unless its exact boundary executed non-vacuously."""
    if not os.environ.get("NS_INPUT_CHAIN_BREAK"):
        return None
    if "[JIT-CHAIN-BREAK] REFUSED" in text:
        return "CHAIN-BREAK-REFUSED"
    matches = re.findall(
        r"\[JIT-CHAIN-BREAK\] target=[0-9a-f]+ epilogues=(\d+) "
        r"insertions=(\d+) single_blocks=(\d+)", text,
    )
    if not matches:
        return "CHAIN-BREAK-NO-LEDGER"
    if not all(int(value) > 0 for value in matches[-1]):
        return "CHAIN-BREAK-VACUOUS"
    return None


def one_run(tag: str) -> str:
    log = SP / f"iaf-{tag}.log"
    if os.environ.get("NS_INPUT_CURSOR_PATH_PROBE"):
        reach = CURSOR_PATH_REACH
    else:
        reach = os.environ.get(
            "NS_INPUT_REACH",
            "0x502fd752;0x502fd77c;0x1016b8ba:a0,a2;"
            "0x1016b9a6;0x1016ba08;0x1016ba2c;0x1016ba34",
        )
    cmd = [str(REPO / "SheepShaver" / "tools" / "sheep"), "boot",
           "--profile", "newworld-e2e-v0213-904", "--timeout", "900",
           "--env", "NS_M18_CURSOR_LOWMEM_TRACE=1", "--env", "NS_INPUT_MOTION_TRACE=1",
           "--env", "NS_ADB_KEY_TRACE=1", "--env", "NS_M18_ADB_HLE_TRACE=1",
           # The callback processes two report bytes, so counts alone cannot identify
           # whether the Power down or up edge survived. Join both hardware deliveries to
           # adapter/callback/post boundaries; every address uses the documented r24 + 2
           # convention so a mid-instruction false hit cannot manufacture the ledger.
           "--env", f"NS_M18_REACH={reach}"]
    console_env: dict[str, str] = {}
    session.apply_console_transport_env(console_env)
    for k, v in console_env.items():
        cmd += ["--env", f"{k}={v}"]
    if (os.environ.get("NS_INPUT_DRIVER_IRQ_CENSUS") or
            os.environ.get("NS_INPUT_CURSOR_PATH_PROBE")):
        cmd += ["--env", "NS_M18_DRIVER_IRQ_CENSUS=1"]
    if os.environ.get("NS_INPUT_ADAPTER_PACKET_PROBE"):
        # r24 is leader+2: b9a4 observes the beq immediately after the driver's
        # gating helper result/count is copied to -4(a6). If failures carry zero
        # here, they exit before the per-key loop and _KeyTrans by construction.
        cmd += ["--env", "NS_PROBE_68K=0x1016b9a4:64@d0,d3,a2,a6,[a6:80]",
                "--env", "NS_M18_TRACE_68K=0x502fd750-0x502fd780"]
    if os.environ.get("NS_INPUT_DRIVER_STEP"):
        cmd += ["--env", "NS_JIT_NO_CHAIN=1"]
    if os.environ.get("NS_INPUT_DRIVER_INTERP"):
        interp_range = os.environ.get("NS_INPUT_DRIVER_INTERP_RANGE", "68060000-68070000")
        cmd += ["--env", f"NS_JIT_INTERP_RANGE={interp_range}"]
    if os.environ.get("NS_INPUT_CHAIN_BREAK"):
        try:
            chain_break = int(os.environ["NS_INPUT_CHAIN_BREAK"], 0)
        except ValueError:
            return f"{tag}: INVALID-CHAIN-BREAK"
        cmd += ["--env", f"NS_JIT_CHAIN_BREAK_PC=0x{chain_break:08x}"]
    if os.environ.get("NS_INPUT_A0_WATCH"):
        # #1126/#1128: latch the first non-pointer 68k A0 inside the arena emulator.
        # Reports the 68k PC that owned the moment, so the producer can be named
        # instead of inferred from the faulting load at the sink. The value is passed
        # through verbatim so the same harness can run the LO-HI positive control
        # (a band of ordinary heap pointers, which must produce hits) without a
        # separate code path that could diverge from the measurement path.
        cmd += ["--env", f"NS_JIT_A0_WATCH={os.environ['NS_INPUT_A0_WATCH']}"]
        if os.environ.get("NS_INPUT_A0_WATCH_MEM"):
            # Watch a guest memory word instead of a register, so naming the writer
            # does not require the trace ring (which the older watchpoint forces on).
            cmd += ["--env",
                    f"NS_JIT_A0_WATCH_MEM={os.environ['NS_INPUT_A0_WATCH_MEM']}"]
        if os.environ.get("NS_INPUT_A0_WATCH_REG"):
            cmd += ["--env",
                    f"NS_JIT_A0_WATCH_REG={os.environ['NS_INPUT_A0_WATCH_REG']}"]
    if os.environ.get("NS_INPUT_VIA_SR_ORDER"):
        # #1128: rolling last-128 IFR.SR latch/read events. The wedge shows the
        # interrupt asserted at the VIA while the guest does not service it, and this
        # is the existing instrument that says whether the guest ever READS IFR in
        # that window -- the difference between "not told" and "told and not acting".
        cmd += ["--env", "NS_M18_VIA_SR_ORDER=1"]
    if os.environ.get("NS_INPUT_EXT_EOI_RING"):
        # #1128: when a Cuda level-1 service is buried under source 0x1d,
        # retain the real IACK/EOI chain instead of inferring its owner from
        # exit totals. Observation-only; no interrupt state is accelerated.
        cmd += ["--env", "NS_M18_EXT_EOI_RING=1"]
    if os.environ.get("NS_INPUT_NO_DISPLAY_VBL"):
        # #1128 discriminator only: prove whether the higher-priority display
        # producer is necessary for the Cuda starvation. This is not a fix --
        # it deliberately removes a guest-visible hardware service.
        cmd += ["--env", "NS_M18_NO_DISPLAY_VBL=1"]
    if os.environ.get("NS_INPUT_WATCH_ADDR"):
        # #1126 crash: name the writer of the corrupt pointer field. The watch check
        # lives in the trace-ring recorder, so the ring gate is not optional here.
        # Addresses are HEX WITHOUT 0x (the parser is base-16) -- passing a 0x form
        # silently watches the wrong address. DUMPS=0 keeps it report-only, which is
        # what a producer hunt needs and costs far less than ring dumps.
        cmd += ["--env", "NS_JIT_TRACE_RING=1",
                "--env", f"NS_JIT_WATCH_ADDR={os.environ['NS_INPUT_WATCH_ADDR']}",
                "--env", f"NS_JIT_WATCH_DUMPS={os.environ.get('NS_INPUT_WATCH_DUMPS', '0')}"]
    if os.environ.get("NS_INPUT_EDGE_TRACE"):
        cmd += ["--env", "NS_JIT_INPUT_EDGE_TRACE=1"]
        if os.environ.get("NS_INPUT_EDGE_PRE_SWEEP"):
            cmd += ["--env", "NS_JIT_INPUT_EDGE_START_PHASE=1",
                    "--env", "NS_JIT_INPUT_EDGE_LATCH_CMD=0x3c"]
        else:
            cmd += ["--env", "NS_JIT_INPUT_EDGE_START_HOST_SHUTDOWN=1"]
        if os.environ.get("NS_INPUT_EDGE_FOLLOW"):
            cmd += ["--env", "NS_JIT_INPUT_EDGE_FOLLOW=1"]
    if os.environ.get("NS_INPUT_PROFILE_DISASM"):
        cmd += ["--env", "NS_JIT_PROFILE=1", "--env", "NS_JIT_PROFILE_DISASM=1"]
    if os.environ.get("NS_INPUT_DR_STACK_TRANSITIONS") is not None:
        cmd += ["--env", ("NS_M18_DR_STACK_TRANSITIONS="
                          f"{os.environ['NS_INPUT_DR_STACK_TRANSITIONS']}")]
    if os.environ.get("NS_INPUT_R24_STREAM"):
        cmd += ["--env", f"NS_DR_R24_STREAM={os.environ['NS_INPUT_R24_STREAM']}",
                "--env", "NS_DR_R24_START_HOST_SHUTDOWN=1",
                # Join the host phase to the first pure-68k adapter visit.  A host-only
                # arm fills the stream with ordinary Finder execution before Cuda polls
                # the queued Power edge and therefore cannot observe the input boundary.
                "--env", "NS_DR_R24_START_PC=0x502fd750",
                "--env", f"NS_DR_R24_STREAM_MAX={os.environ.get('NS_INPUT_R24_STREAM_MAX', '2000000')}"]
    with log.open("w") as fh:
        proc = subprocess.Popen(mark_test_boot(cmd), cwd=REPO, stdout=fh, stderr=subprocess.STDOUT)

    boot_log = port = wrapper_pid = None
    deadline = time.monotonic() + 150
    while time.monotonic() < deadline and (boot_log is None or port is None):
        t = log.read_text(errors="replace")
        m = re.search(r"assigned per-slot port (\d+)", t)
        if m and port is None:
            port = int(m.group(1))
        m = re.search(r"→ (\S+/boot\.log)", t)
        if m and boot_log is None:
            boot_log = Path(m.group(1))
        time.sleep(1)
    if not boot_log or not port:
        proc.terminate()
        return f"{tag}: SETUP-FAILED"

    deadline = time.monotonic() + 260
    while time.monotonic() < deadline:
        t = boot_log.read_text(errors="replace")
        if "[READY] desktop settled" in t:
            break
        if "EXC-NK] FATAL" in t:
            proc.terminate()
            return f"{tag}: PRE-S2B-ABORT (measured nothing)"
        time.sleep(2)
    else:
        proc.terminate()
        return f"{tag}: NO-READY"
    time.sleep(3)

    before = span(boot_log.read_text(errors="replace"))
    sock = socket_path_from_log(boot_log.read_text(errors="replace"))
    if sock is None:
        proc.terminate()
        return f"{tag}: NO-RPC-ENDPOINT"
    pre_point_before = cursor_point(sock)

    if os.environ.get("NS_INPUT_EDGE_PRE_SWEEP"):
        with RpcClient.connect(sock) as rpc:
            rpc.invoke_int32(RPC_INPUT_TRACE_PHASE, 1)

    # Sweep the pointer in the gap, immediately before asking for shutdown.
    pre_delivered = 0
    vnc = None
    try:
        vnc = session.open_console_for_log(boot_log, legacy_port=port)
        for (x, y) in SWEEP:
            try:
                vnc.move(x, y, settle=0.7)
                pre_delivered += 1
            except Exception:  # noqa: BLE001
                pass
    except Exception as exc:  # noqa: BLE001
        return f"{tag}: VNC-FAILED {exc}"
    time.sleep(3)
    after = span(boot_log.read_text(errors="replace"))
    pre_point_after = cursor_point(sock)

    # Do not manufacture a shutdown correlation after the pointer is already stuck.
    # This is #1128-shaped evidence in its own right; Power injection would only mix a
    # second stimulus into the causal window and previously drove the frozen path into
    # a repeatable SIGSEGV before the post-arm observer could report.
    # NS_INPUT_FORCE_POWER=1 keeps the Power request even when the pre-sweep pointer is
    # already stuck. WHY: a census of all 108 boot logs on the host found 16 of 16 crashes
    # carrying the #1126 signature (ea=0x440043fa0072, r24=10218eee) had Power injected
    # first and ZERO had none, so the early return below suppresses the frozen-path crash
    # arm entirely -- that arm looks clean because the stimulus was never delivered, not
    # because the defect is gone.
    #
    # SCOPE, measured: this does NOT make the crash unreachable in general. Run
    # 20260825-113324.40645 crashed with the full signature on a NON-frozen pointer, where
    # this gate is a no-op and the stock path behaves identically. Only the frozen-path
    # subset is recovered here. Default-off, so stock runs keep the interpretation hygiene
    # the early return was added for; a run made with it set on an already-frozen pointer
    # MUST be reported as frozen-path, never as a clean passing-path crash.
    if (not os.environ.get("NS_INPUT_FORCE_POWER")) and (
            pre_point_before is None or pre_point_after is None or
            not point_moved(pre_point_before, pre_point_after)):
        vnc.close()
        proc.terminate()
        try:
            proc.wait(timeout=60)
        except subprocess.TimeoutExpired:
            pass
        final = boot_log.read_text(errors="replace")
        fast_path.receipts(final, runner=f"input-at-failure ({tag})")
        treatment_error = chain_break_error(final)
        if treatment_error:
            return f"{tag}: INVALID-TREATMENT({treatment_error})"
        crashed = "SIGSEGV" in final
        return (f"{tag}: PRE-POINTER-{'CRASHED' if crashed else 'FROZEN'} "
                f"pre-sweep={pre_delivered}/{len(SWEEP)} pre-span={before}->{after} "
                f"pre-point={pre_point_before}->{pre_point_after}")

    # Now request shutdown exactly as the harness does: SIGUSR1 to the wrapper's lease PID.
    lease = boot_log.parent.parent.parent / "lease"
    pid = None
    for line in lease.read_text(errors="replace").splitlines():
        if line.startswith("wrapper_pid="):
            pid = int(line.split("=", 1)[1])
    if pid is None:
        proc.terminate()
        return f"{tag}: NO-WRAPPER-PID"
    os.kill(pid, signal.SIGUSR1)

    # Measure the blocked task's actual wait.  The old result labelled the pre-request
    # sweep "pointer=MOVED", which could not distinguish a Power-specific loss from a
    # general input-service failure beginning just after that sweep.  Keep the same VNC
    # session (Twisted's reactor cannot be restarted) and stimulate it again after the wall.
    post_before = post_after = None
    post_point_before = post_point_after = None
    post_delivered = 0
    time.sleep(8)
    if "[BOOT] modal candidate" not in boot_log.read_text(errors="replace"):
        post_before = span(boot_log.read_text(errors="replace"))
        post_point_before = cursor_point(sock)
        for (x, y) in reversed(SWEEP):
            try:
                vnc.move(x, y, settle=0.7)
                post_delivered += 1
            except Exception:  # noqa: BLE001
                pass
            point = cursor_point(sock)
            if point is not None:
                post_point_after = point
            elif "SIGSEGV" in boot_log.read_text(errors="replace"):
                break
        time.sleep(3)
        post_after = span(boot_log.read_text(errors="replace"))
        if post_point_after is None:
            post_point_after = cursor_point(sock)
    vnc.close()

    # LONG WINDOW, deliberately. PH_WAIT_DIALOG never gives up, so "no dialog" has always
    # really meant "no dialog before the run ended" (~6 s). A guest servicing its event chain
    # far more slowly is indistinguishable from a stopped one inside that window. Hold the run
    # open for minutes and sample late: if the dialog and the cursor eventually arrive, this is
    # LATENCY; if they never do after 240 s, it is genuinely stopped.
    late = []
    deadline = time.monotonic() + 240
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            break
        t = boot_log.read_text(errors="replace")
        if "[BOOT] modal candidate" in t:
            late.append(f"dialog@{int(time.monotonic()-(deadline-240))}s")
            break
        time.sleep(5)
    late_span = span(boot_log.read_text(errors="replace"))
    try:
        proc.wait(timeout=120)
    except subprocess.TimeoutExpired:
        proc.terminate()
        try:
            proc.wait(timeout=60)
        except subprocess.TimeoutExpired:
            pass
    final = boot_log.read_text(errors="replace")
    fast_path.receipts(final, runner=f"input-at-failure ({tag})")
    treatment_error = chain_break_error(final)
    if treatment_error:
        return f"{tag}: INVALID-TREATMENT({treatment_error})"

    powerdown = "[CUDA] authentic guest POWERDOWN acknowledged" in final
    crashed = "SIGSEGV" in final
    modal = "[BOOT] modal candidate" in final
    keydel = final.count("class=power")
    # Per-arm instrument, not cumulative growth: "NEVER OBSERVED" is its own outcome and a
    # saturated baseline cannot mask a real sweep.
    if modal:
        ptr = "NOT-TESTED(dialog-present)"
    elif post_point_before and post_point_after:
        ptr = "MOVED" if point_moved(post_point_before, post_point_after) else "FROZEN"
    else:
        ptr = "NO-POST-CENSUS"
    verdict = ("EMULATOR-SIGSEGV" if crashed else
               ("SHUTDOWN-OK" if powerdown else "SHUTDOWN-FAILED"))
    return (f"{tag}: {verdict} pointer={ptr} modal={'yes' if modal else 'NO'} "
            f"key_lines={keydel} pre-sweep={pre_delivered}/{len(SWEEP)} "
            f"pre-span={before}->{after} pre-point={pre_point_before}->{pre_point_after} "
            f"post-sweep={post_delivered}/{len(SWEEP)} post-span={post_before}->{post_after} "
            f"post-point={post_point_before}->{post_point_after} "
            f"late={late_span} {' '.join(late)}")


if __name__ == "__main__":
    # ONE run per process, deliberately: the VNC client is twisted-based and its reactor
    # cannot be restarted, so a second Vnc() in the same process raises
    # ReactorNotRestartable. Loop in the shell, not here.
    tag = sys.argv[1] if len(sys.argv) > 1 else "run1"
    print(one_run(tag), flush=True)
