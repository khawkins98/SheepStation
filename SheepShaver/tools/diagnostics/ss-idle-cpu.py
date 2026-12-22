#!/usr/bin/env python3
"""Idle-CPU A/B harness (#421): boot NewWorld to a settled Finder, sample idle
CPU over three consecutive steady-state windows, then SIGTERM so the atexit
instruments dump.

Deliberately does NOT drive input -- ss-input-latency.py owns that, and its
20s mouse circle pollutes an idle measurement. Use this one to ask "what does
the emulator cost while the guest is doing nothing".

  Usage: ss-idle-cpu.py <label> <binary> [NS_FOO=bar ...]

Reports per window: whole-process CPU, and the per-thread split (which thread
grew), because "80% of a core" is unattributed until you know whose core it is.
Never a single capture: one 10s window read 90% and the next 21% during #420, so three
consecutive windows are the minimum.

<binary> is installed over src/Unix/SheepShaver. That OVERWRITES the build
output, so a later `make` can consider it up to date and skip the relink --
always `rm -f src/Unix/SheepShaver` when building variants and `cmp` them to
prove they differ.
"""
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

from ss_measurement_lease import LeaseError, stop_unadmitted_launcher, wait_for_run

SS = Path(__file__).resolve().parents[1].parent

label, binary = sys.argv[1], sys.argv[2]
extra_env = sys.argv[3:]

if Path(binary).resolve() != (SS / "src/Unix/SheepShaver").resolve():
    subprocess.run(["cp", binary, str(SS / "src/Unix/SheepShaver")], check=True)

# Supported Mac OS 9.2.2 arm (AGENTS.md "Build, test, boot"): the universal installer
# attached read-only as the optical, with the profile's extracted v02.28 ROM asset
# (`rom-newworld-922`, which must resolve). This used to pin `newworld-e2e`, the retired
# 9.2.1/v02.27 rig (#3646), so an idle number measured a pairing no user runs. Check
# `rom=v02.28` and `osVersion=0x0922` in boot.log before quoting a result. Not yet
# measured on this arm: whether the installer reaches [READY] inside the 190 s wait below.
iso = subprocess.run([str(SS / "tools/sheep"), "resolve", "iso-922"],
                     capture_output=True, text=True)
if iso.returncode or not iso.stdout.strip():
    print(f"FATAL-HARNESS[{label}]: sheep could not resolve iso-922: "
          f"{iso.stderr.strip() or 'no path'}", flush=True)
    sys.exit(4)

run_label = f"idle-{uuid.uuid4().hex}"
cmd = [str(SS / "tools/sheep"), "boot", "--profile", "newworld-native-product-v0228",
       "--optical", iso.stdout.strip(),
       "--label", run_label,
       "--timeout", "200", "--skip-build-check", "--env", "NS_IDLE_STAT=1"]
for kv in extra_env:
    cmd += ["--env", kv]
invocation_start = int(time.time())
proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                        text=True, start_new_session=True)

import threading
threading.Thread(target=lambda: list(proc.stdout), daemon=True).start()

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
print(f"[{label}] slot={slot} rundir={rundir}", flush=True)


def log_text():
    try:
        return identity.read_log()
    except LeaseError as exc:
        print(f"FATAL-HARNESS[{label}]: {exc}", flush=True)
        sys.exit(4)


ready = False
while time.time() - t0 < 190:
    if "[READY]" in log_text():
        ready = True
        break
    if proc.poll() is not None:
        break
    time.sleep(1.0)
t_ready = time.time() - t0
print(f"[{label}] ready={ready} at t={t_ready:.1f}s", flush=True)

samples = []
if ready:
    identity.revalidate()
    emupid = identity.emu_pid

    def cpu_secs(pid):
        r = subprocess.run(["ps", "-o", "time=", "-p", str(pid)],
                           capture_output=True, text=True)
        t = r.stdout.strip()
        if not t:
            return None
        s = 0.0
        for p in t.replace("-", ":").split(":"):
            s = s * 60 + float(p)
        return s

    def thread_cpu(pid):
        r = subprocess.run(["ps", "-M", "-p", str(pid)],
                           capture_output=True, text=True)
        out = []
        for ln in r.stdout.splitlines()[1:]:
            m = re.search(r"(\d+[:.]\d+[:.]\d+)\s*$", ln.rstrip())
            if m:
                parts = m.group(1).replace(".", ":").split(":")
                s = 0.0
                for q in parts[:-1]:
                    s = s * 60 + float(q)
                out.append(s + float(parts[-1]) / 100.0)
        return out

    # 30s of settling: the acceptance criterion measures steady state, and the
    # desktop is still finishing work right after [READY].
    time.sleep(30.0)
    prev, prev_t = cpu_secs(emupid), thread_cpu(emupid)
    for w in range(3):
        time.sleep(10.0)
        cur, cur_t = cpu_secs(emupid), thread_cpu(emupid)
        if prev is not None and cur is not None:
            samples.append(cur - prev)
            per = ""
            if prev_t and cur_t and len(prev_t) == len(cur_t):
                per = " threads " + " ".join(
                    f"t{i}:{b-a:.2f}" for i, (a, b) in enumerate(zip(prev_t, cur_t))
                    if b - a > 0.05)
            print(f"[{label}] idle w{w}: {cur-prev:.2f}s "
                  f"({(cur-prev)*10:.0f}% core){per}", flush=True)
        prev, prev_t = cur, cur_t

# Terminate only the wrapper that our pinned lease still owns.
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
Path(f"/tmp/i421-{label}.log").write_text(txt)
print(f"=== {label} (ready={ready} t_ready={t_ready:.1f}s "
      f"idle={[round(s*10) for s in samples]}% core) ===", flush=True)
for ln in txt.splitlines():
    if any(k in ln for k in ("[IDLE-STAT]", "[ESCHED]", "[ESCHED-PUMP]")):
        print(ln.strip(), flush=True)
print(f"full log: /tmp/i421-{label}.log  diag: {rundir}/jit_diag.log", flush=True)
