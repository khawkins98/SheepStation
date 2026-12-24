#!/usr/bin/env python3
"""Input-latency A/B harness: boot NewWorld to a settled Finder, drive a
deterministic mouse circle over VNC, and report the input-path instruments.

This is the harness behind the #416/#420/#424/#426 numbers (ADB service rate,
input drain age, late-frame fraction, autopoll skip split, idle CPU). It exists
so those measurements are REPRODUCIBLE rather than just asserted in a PR.

  Usage: ss-input-latency.py <label> <binary> [NS_FOO=bar ...]

  <binary>  is installed over src/Unix/SheepShaver, so pass an explicitly built
            A/B variant. WARNING: because this OVERWRITES the build output, a
            later `make` can consider it up to date and silently skip the
            relink -- always force a relink (`rm -f src/Unix/SheepShaver`) when
            building variants, and `cmp` them to prove they differ. Three
            separate stale-binary mismeasurements in one session came from this.

What it reports:
  [ADB-LAT]     drains/s + mean/max drain age + age histogram (the LATE-FRAME
                fraction, drains >= 16.7ms, is the sound smoothness metric --
                NOT units_out/units_in, which is a net accumulator and cancels)
  [CUDA-SRLAT]  per-SR-byte latency, split into guest-owned and ours
  [CUDA]        apoll_skipsplit -- attribute non-delivering polls; `empty` is a
                normal idle bus, `busy` is real congestion
  idle CPU      three consecutive 10s steady-state windows (never one capture)

Mouse transport (#2048): this tool measures the ADB path only. Since the
newworld-e2e profile's default `mousebus=auto` selects USB whenever the NewWorld
OHCI+HID mouse is present, an unpinned run routes VNC motion around ADB and the
ADB instruments read `events=0` -- a blind instrument, not a zero latency. The
tool therefore pins `--mousebus adb`, requires the boot log's
`[input] mouse transport: adb` line and a non-zero `[ADB-LAT] events=`, and
exits 2 (UNMEASURED) otherwise. What it does NOT establish: anything about the
USB mouse path users get by default on NewWorld. There is no USB-side
drain-age receipt yet; a USB latency claim needs one.

Caveat on `drains/s`: the [ADB-LAT] window spans first-to-last event, which
includes the idle CPU-sampling period, so the RATE is depressed relative to a
drive-only window. Compare histograms and mean age across runs, or compare
rates only between runs of this same script.
"""
import math
import os
import re
import subprocess
import sys
import time
import uuid
from pathlib import Path

_TOOLS = Path(__file__).resolve().parents[1]
for _sub in (_TOOLS, _TOOLS / "core", _TOOLS / "diagnostics"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))

from ss_measurement_lease import (LeaseError, stop_unadmitted_launcher,
                                  vnc_guard_source, wait_for_run)

# Repo-relative: tools/ -> SheepShaver/
SS = Path(__file__).resolve().parents[1].parent
VENV = SS / "e2e/.venv/bin/python3"

label, binary = sys.argv[1], sys.argv[2]
extra_env = sys.argv[3:]          # optional extra "K=V" overlays

# Install the requested binary.
src_path = Path(binary).resolve()
dst_path = (SS / "src/Unix/SheepShaver").resolve()
if src_path != dst_path:
    subprocess.run(["cp", str(src_path), str(dst_path)], check=True)
subprocess.run(["touch", str(dst_path)], check=True)

env = dict(os.environ)
run_label = f"input-{uuid.uuid4().hex}"
_cmd = [str(SS / "tools/sheep"), "boot", "--profile", "newworld-e2e",
        "--label", run_label,
        "--timeout", "200", "--skip-build-check",
        "--env", "NS_ADB_LAT=1", "--env", "NS_CUDA_SR_LAT=1",
        "--env", "NS_ESCHED_PUMPSTAT=1"]
for kv in extra_env:
    _cmd += ["--env", kv]
# Pin the ADB mouse transport. `sheep boot -- ...` forwards to ss-slot-boot.sh,
# whose own `--` forwards the rest to the emulator (the same shape
# run_newworld_benchmark.py uses). Without this, mousebus=auto selects USB on
# the newworld-e2e profile and every ADB counter below reads zero (#2048).
_cmd += ["--", "--", "--mousebus", "adb"]
invocation_start = int(time.time())
proc = subprocess.Popen(
    _cmd,
    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env,
    start_new_session=True)

# Drain the wrapper's stdout continuously; a full pipe would stall the run.
import threading
_wrapper_out = []
threading.Thread(target=lambda: _wrapper_out.extend(proc.stdout),
                 daemon=True).start()

t0 = time.time()
try:
    identity = wait_for_run(proc, run_label, invocation_start)
except LeaseError as exc:
    print(f"FATAL-HARNESS[{label}]: {exc}", flush=True)
    try:
        stop_unadmitted_launcher(proc)
    except (LeaseError, subprocess.TimeoutExpired) as cleanup_exc:
        print(f"FATAL-HARNESS[{label}]: launcher cleanup: {cleanup_exc}", flush=True)
    sys.exit(4)
rundir, slot = identity.rundir, identity.slot
port = 5900 + slot
print(f"[{label}] slot={slot} port={port} rundir={rundir}", flush=True)


def log_text():
    try:
        return identity.read_log()
    except LeaseError as exc:
        print(f"FATAL-HARNESS[{label}]: {exc}", flush=True)
        sys.exit(4)


# Phase 2: wait for [READY].
ready = False
while time.time() - t0 < 190:
    if "[READY]" in log_text():
        ready = True
        break
    if proc.poll() is not None:
        break
    time.sleep(1.0)

print(f"[{label}] ready={ready} at t={time.time()-t0:.1f}s", flush=True)

drove = 0
cpu_samples = []
if ready:
    time.sleep(3.0)  # let the desktop settle
    # Idle-window CPU: a per-deadline pump could spin where the 10ms cap did not.
    def cpu_secs(p):
        r = subprocess.run(["ps", "-o", "time=", "-p", str(p)],
                           capture_output=True, text=True)
        t = r.stdout.strip()          # [dd-]hh:mm:ss(.ff)
        if not t:
            return None
        parts = t.replace("-", ":").split(":")
        s = 0.0
        for p_ in parts:
            s = s * 60 + float(p_)
        return s

    try:
        identity.revalidate()
        emupid = identity.emu_pid
        # Per-thread CPU across one idle window: which thread grew?
        def threads(p):
            r = subprocess.run(["ps", "-M", "-p", str(p)],
                               capture_output=True, text=True)
            out = []
            for ln in r.stdout.splitlines()[1:]:
                mm = re.search(r"(\d+[:.]\d+[:.]\d+)\s*$", ln.rstrip())
                if not mm:
                    mm = re.search(r"(\d+:\d+\.\d+)", ln)
                if mm:
                    parts = mm.group(1).replace(".", ":").split(":")
                    s = 0.0
                    for q in parts[:-1]:
                        s = s * 60 + float(q)
                    out.append(s + float(parts[-1]) / 100.0)
            return out

        ta = threads(emupid)
        time.sleep(10.0)
        tb = threads(emupid)
        if ta and tb and len(ta) == len(tb):
            deltas = [f"t{i}:{b-a:.2f}" for i, (a, b) in enumerate(zip(ta, tb))
                      if b - a > 0.05]
            print(f"[{label}] per-thread 10s deltas: {' '.join(deltas)}", flush=True)

        # Sample three consecutive 10s windows so post-READY settling is
        # distinguishable from steady-state idle.
        prev = cpu_secs(emupid)
        for w in range(3):
            time.sleep(10.0)
            cur = cpu_secs(emupid)
            if prev is not None and cur is not None:
                print(f"[{label}] idle w{w} (+{10*(w+1)}s): "
                      f"delta={cur-prev:.2f}s ({(cur-prev)*10:.0f}% core)", flush=True)
                cpu_samples.append(cur - prev)
            prev = cur
    except LeaseError as exc:
        print(f"FATAL-HARNESS[{label}]: {exc}", flush=True)
        sys.exit(4)
    except Exception as e:
        print(f"[{label}] cpu sample failed: {e}")
    drive = f'''
import math, time
from pathlib import Path
from vncdotool import api
{vnc_guard_source(identity.path, identity.wrapper_pid, identity.emu_pid,
                  identity.start, identity.rundir, run_label)}
check_lease()
c = api.connect("127.0.0.1::{port}")
cx, cy, r = 320, 240, 140
n = 0
t_end = time.time() + 20.0
i = 0
while time.time() < t_end:
    check_lease()
    a = (i % 120) * (2 * math.pi / 120)
    c.mouseMove(int(cx + r * math.cos(a)), int(cy + r * math.sin(a)))
    n += 1
    i += 1
    time.sleep(0.008)
print("MOVES=%d" % n)
c.disconnect()
api.shutdown()
'''
    try:
        identity.revalidate()
        rd = subprocess.run([str(VENV), "-c", drive], capture_output=True,
                            text=True, timeout=90)
        if "LEASE_IDENTITY_LOST" in rd.stderr:
            raise LeaseError("slot lease changed during VNC input")
        m = re.search(r"MOVES=(\d+)", rd.stdout)
        if m:
            drove = int(m.group(1))
        else:
            print(f"[{label}] drive stderr: {rd.stderr[-400:]}")
    except LeaseError as exc:
        print(f"FATAL-HARNESS[{label}]: {exc}", flush=True)
        sys.exit(4)
    except subprocess.TimeoutExpired:
        print(f"[{label}] drive TIMEOUT")

print(f"[{label}] moves={drove}", flush=True)

# Phase 3: terminate so the atexit dumps fire, then collect.
try:
    identity.terminate()
except (LeaseError, ProcessLookupError) as exc:
    print(f"FATAL-HARNESS[{label}]: termination refused: {exc}", flush=True)
    sys.exit(4)

try:
    proc.wait(timeout=90)
except subprocess.TimeoutExpired:
    proc.kill()

try:
    txt = identity.read_final_log()
except LeaseError as exc:
    print(f"FATAL-HARNESS[{label}]: {exc}", flush=True)
    sys.exit(4)
out = [f"=== {label} (ready={ready} moves={drove}) ==="]
for ln in txt.splitlines():
    if "[ADB-LAT]" in ln or "[CUDA-SRLAT]" in ln:
        out.append(ln.strip())
print("\n".join(out), flush=True)

Path(f"/tmp/i416-{label}.log").write_text(txt)

# Refuse to report a blind instrument as a measurement. The transport line is
# printed once at startup by main_unix.cpp; `[ADB-LAT] window=... events=N` is
# the atexit dump from shared/adb.cpp (absent if the process died before exit).
transport = re.search(r"\[input\] mouse transport: (\w+)", txt)
events = re.search(r"\[ADB-LAT\] window=[\d.]+s events=(\d+)", txt)
problems = []
if not transport or transport.group(1) != "adb":
    problems.append("mouse transport is "
                    + (transport.group(1) if transport else "unreported")
                    + ", not adb")
if not events:
    problems.append("no [ADB-LAT] atexit dump in the boot log")
elif int(events.group(1)) == 0:
    problems.append("[ADB-LAT] events=0 (no host motion reached ADB)")
if not ready or drove == 0:
    problems.append(f"ready={ready} moves={drove}")
if problems:
    print(f"UNMEASURED[{label}]: " + "; ".join(problems), flush=True)
    sys.exit(2)
print(f"MEASURED[{label}]: transport=adb events={events.group(1)} moves={drove}",
      flush=True)
