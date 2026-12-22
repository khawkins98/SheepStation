#!/usr/bin/env python3
"""
ss-oracle-reach.py -- one-shot, SOUND "does the QEMU oracle ever execute guest PC X?" tool.

Motivation (2026-07-19 session): a naive check ("grep an r24 stream/ring for the PC")
gave THREE false negatives this session because the captured window (ring buffer size,
stream cap, or the plugin's default ROM-only capture filter) simply didn't cover the PC
in question -- absence-from-capture is NOT proof of never-executed. The only SOUND test
is the NS_R24_STOP_PC binary probe: arm the QEMU oracle to STOP the instant its 68k PC
(r24) *first* reaches the target and dump immediately. If it never stops and instead
boots all the way to Finder, the PC is genuinely never executed by the oracle.

This script wraps that probe end-to-end, handling the gotchas:
  - Accepts either canonical SheepShaver ROM form (0x50000000..0x503fffff),
    QEMU-virt ROM form (0xffc00000..0xffffffff), or a raw non-ROM address.
  - Rebases ONLY between those two canonical ROM windows with the standing constant
    ss_delta = 0xafc00000 (0x50000000 -> 0xffc00000; see qemu-rig.sh's own
    "ORACLE-VERSION" log line, which stamps this same constant on every rig capture).
    A loaded-System RAM PC such as 0x004cf310 is passed to QEMU unchanged.  Such
    relocated System addresses are run/configuration-specific and are not portable
    cross-rig identities; the caller must obtain the raw PC from the oracle run being
    probed.
  - Decides NS_R24_NOFILTER automatically: the plugin's STOP check only fires within its
    68k-PC capture window, which DEFAULTS to the mac99 ROM range 0xffc00000..0xffffffff
    (qemu-r24-plugin.c ~line 128 g_lo/g_hi, gated at the window check around line 463/497).
    A System-RAM PC (rebased value outside that window) will NEVER trip a plain STOP --
    NS_R24_NOFILTER=1 is REQUIRED for those, and this script sets it for you.
  - Boots the rig with the plugin attached, waits out the full ladder (the rig script
    sleeps a fixed schedule regardless of early QEMU self-exit -- this is normal, not a
    hang), then sends a monitor `quit` to force any buffered plugin output to flush to
    qemu.log before parsing.
  - Parses qemu.log for the definitive outcomes:
      REACHED     -- "[R24RING-QEMU] ... NS_R24_STOP_PC r24=0x... reached" present.
      NOT-REACHED -- no STOP line, but finder.ppm exists (oracle booted clean to Finder
                     without ever hitting the PC) -- a SOUND negative.
      UNMEASURED  -- neither signal (rig stall / timeout, which the qemu-rig.sh header
                     notes happens on roughly 1/3 of QEMU CD boots) -- retry, don't
                     report as NOT-REACHED.
  - Builds /tmp/qemu-r24-plugin.so automatically if missing.

Address worlds:
    0x50000000..0x503fffff  canonical SheepShaver ROM; rebase by +0xafc00000
    0xffc00000..0xffffffff canonical QEMU ROM; use raw and show SheepShaver ROM peer
    everything else        raw QEMU probe PC; NEVER apply the ROM delta

Usage:
    python3 tools/ss-oracle-reach.py 0x5019d000 [0x5004b396 ...]
    python3 tools/ss-oracle-reach.py 0xffd9d000              # QEMU-virt form also accepted
    python3 tools/ss-oracle-reach.py 0x004cf310              # raw oracle System PC
    python3 tools/ss-oracle-reach.py --timeout 70 --ladder 60 0x5019d000

Each PC is a SEQUENTIAL boot (~70s each with default timing) -- this is inherent to the
probe (you must re-boot the oracle with a fresh NS_R24_STOP_PC per target; see the
plugin's own header comment on this cost).

Cleanup: only ever touches its own /tmp/oracle-reach-<pc>/ rundirs and only ever signals
the exact QEMU pid printed into that rundir's qemu.pid -- never a kill-by-name.
"""

import argparse
import os
import signal
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
QEMU_RIG = os.path.join(HERE, "qemu_oracle/qemu-rig.sh")
QEMU_MON = os.path.join(HERE, "qemu_oracle/qemu-mon.py")
PLUGIN_SRC = os.path.join(HERE, "qemu_oracle/qemu-r24-plugin.c")
PLUGIN_SO = "/tmp/qemu-r24-plugin.so"

# SS guest ROM base (0x50000000) <-> QEMU mac99 ROM window (0xffc00000).
# Stamped identically in qemu-rig.sh's "ORACLE-VERSION ... ss_delta=0xafc00000" line.
SS_TO_VIRT_DELTA = 0xAFC00000
MASK32 = 0xFFFFFFFF

# These are the only two address worlds for which the delta is defined. Loaded-System
# RAM is relocated independently by each boot and must remain a raw oracle address.
SS_ROM_WINDOW_LO = 0x50000000
SS_ROM_WINDOW_HI = 0x503FFFFF
ROM_WINDOW_LO = 0xFFC00000
ROM_WINDOW_HI = 0xFFFFFFFF


def eprint(*a, **kw):
    print(*a, file=sys.stderr, **kw)
    sys.stderr.flush()


def build_plugin_if_missing():
    if os.path.exists(PLUGIN_SO):
        return
    if not os.path.exists(PLUGIN_SRC):
        eprint(f"[ss-oracle-reach] ERROR: plugin source missing: {PLUGIN_SRC}")
        sys.exit(1)
    eprint(f"[ss-oracle-reach] {PLUGIN_SO} missing -- building it")
    try:
        pkg = subprocess.run(
            ["pkg-config", "--cflags", "glib-2.0"],
            capture_output=True, text=True, check=True,
        )
    except Exception as exc:
        eprint(f"[ss-oracle-reach] ERROR: pkg-config glib-2.0 failed: {exc}")
        sys.exit(1)
    cflags = pkg.stdout.split()
    cmd = [
        "cc", "-O2", "-fPIC", "-shared", "-Wl,-undefined,dynamic_lookup",
        "-I/opt/homebrew/include", *cflags,
        PLUGIN_SRC, "-o", PLUGIN_SO,
    ]
    eprint(f"[ss-oracle-reach] $ {' '.join(cmd)}")
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        eprint("[ss-oracle-reach] ERROR: plugin build failed:")
        eprint(r.stdout)
        eprint(r.stderr)
        sys.exit(1)
    eprint(f"[ss-oracle-reach] built {PLUGIN_SO}")


def parse_pc(arg):
    s = arg.strip()
    if s.lower().startswith("0x"):
        s = s[2:]
    try:
        return int(s, 16) & MASK32
    except ValueError:
        eprint(f"[ss-oracle-reach] ERROR: not a hex address: {arg!r}")
        sys.exit(1)


def normalize(pc):
    """Return an explicit address-world mapping for a 68k PC.

    The SS/QEMU delta is a ROM mapping, not a general guest-address transform.
    Non-ROM PCs therefore remain raw. In particular, loaded-System RAM addresses
    are relocation products and have no portable SheepShaver peer.
    """
    if SS_ROM_WINDOW_LO <= pc <= SS_ROM_WINDOW_HI:
        return {
            "input": pc,
            "probe": (pc + SS_TO_VIRT_DELTA) & MASK32,
            "ss_rom": pc,
            "world": "sheep-rom",
        }
    if ROM_WINDOW_LO <= pc <= ROM_WINDOW_HI:
        return {
            "input": pc,
            "probe": pc,
            "ss_rom": (pc - SS_TO_VIRT_DELTA) & MASK32,
            "world": "qemu-rom",
        }
    return {
        "input": pc,
        "probe": pc,
        "ss_rom": None,
        "world": "raw",
    }


def run_one(pc_arg, timeout, ladder, verbose):
    pc = parse_pc(pc_arg)
    address = normalize(pc)
    virt = address["probe"]

    in_rom_window = ROM_WINDOW_LO <= virt <= ROM_WINDOW_HI
    nofilter = not in_rom_window

    rundir = f"/tmp/oracle-reach-{virt:08x}"
    subprocess.run(["rm", "-rf", rundir])
    os.makedirs(rundir, exist_ok=True)

    env = os.environ.copy()
    env["NS_R24_STOP_PC"] = f"0x{virt:08x}"
    if nofilter:
        env["NS_R24_NOFILTER"] = "1"
    else:
        env.pop("NS_R24_NOFILTER", None)
    env["QEMU_EXTRA_ARGS"] = f"-plugin {PLUGIN_SO} -d plugin"

    if address["ss_rom"] is not None:
        address_desc = (
            f"{address['world']} 0x{pc:08x} "
            f"(Sheep ROM 0x{address['ss_rom']:08x}, QEMU ROM 0x{virt:08x})"
        )
    else:
        address_desc = (
            f"raw non-ROM 0x{virt:08x} (no rebase; relocated System PCs are "
            "not cross-rig portable)"
        )
    eprint(f"[ss-oracle-reach] === PC {address_desc} "
           f"{'ROM-window' if in_rom_window else 'NOFILTER=1'} rundir={rundir} ===")

    cmd = [QEMU_RIG, "--rundir", rundir, "--timeout", str(timeout), "--ladder", str(ladder)]
    try:
        r = subprocess.run(
            cmd, env=env, capture_output=True, text=True, timeout=timeout + 120,
        )
        if verbose:
            eprint(r.stdout)
            eprint(r.stderr)
    except subprocess.TimeoutExpired:
        eprint("[ss-oracle-reach] WARNING: qemu-rig.sh itself timed out (script hang, "
               "not just a slow boot) -- treating as UNMEASURED")

    # The rig leaves QEMU running (or it may have self-exited after STOP fired); either
    # way, force a monitor `quit` so any buffered plugin stderr output flushes to
    # qemu.log before we parse it.
    mon_sock = os.path.join(rundir, "mon.sock")
    if os.path.exists(mon_sock):
        try:
            subprocess.run(
                [sys.executable, QEMU_MON, "--sock", mon_sock, "quit"],
                capture_output=True, text=True, timeout=10,
            )
        except Exception as exc:
            eprint(f"[ss-oracle-reach] (monitor quit failed, non-fatal: {exc})")
    time.sleep(3)  # let qemu actually exit / flush its log before we read it

    qemu_log = os.path.join(rundir, "qemu.log")
    log_text = ""
    if os.path.exists(qemu_log):
        with open(qemu_log, "r", errors="replace") as f:
            log_text = f.read()

    reached = False
    evidence = ""
    for line in log_text.splitlines():
        if "R24RING-QEMU" in line and "NS_R24_STOP_PC" in line and "reach" in line.lower():
            reached = True
            evidence = line.strip()
            break

    finder_ppm = os.path.join(rundir, "finder.ppm")
    booted_finder = os.path.exists(finder_ppm) and os.path.getsize(finder_ppm) > 0

    if reached:
        verdict = "REACHED"
    elif booted_finder:
        verdict = "NOT-REACHED"
        evidence = (f"no STOP line in qemu.log; finder.ppm captured "
                    f"({os.path.getsize(finder_ppm)} bytes) -- oracle booted to Finder "
                    f"without ever hitting this PC")
    else:
        verdict = "UNMEASURED"
        evidence = ("no STOP line and no finder.ppm -- rig stall/timeout "
                    "(known ~1/3 flake rate on QEMU CD boots); retry, do NOT "
                    "treat as NOT-REACHED")

    # Cleanup: only our own rundir's own recorded pid, never kill-by-name.
    pidfile = os.path.join(rundir, "qemu.pid")
    if os.path.exists(pidfile):
        try:
            pid = int(open(pidfile).read().strip())
            os.kill(pid, 0)  # raises if not alive
            eprint(f"[ss-oracle-reach] qemu pid {pid} still alive after quit -- SIGTERM")
            os.kill(pid, signal.SIGTERM)
        except (ProcessLookupError, ValueError):
            pass
        except PermissionError:
            pass

    return {
        "input": pc, "ss_rom": address["ss_rom"], "virt": virt,
        "world": address["world"], "verdict": verdict, "evidence": evidence,
        "rundir": rundir, "nofilter": nofilter,
    }


def main():
    ap = argparse.ArgumentParser(
        description="Sound REACHED/NOT-REACHED/UNMEASURED check: does the QEMU 9.0.1 "
                    "oracle ever execute guest PC X?",
    )
    ap.add_argument("pcs", nargs="+",
                     help="one or more 68k PCs: canonical SheepShaver ROM "
                          "(0x50000000..0x503fffff), QEMU ROM "
                          "(0xffc00000..0xffffffff), or a raw non-ROM/System PC")
    ap.add_argument("--timeout", type=int, default=70,
                     help="rig timeout in seconds per PC (default 70)")
    ap.add_argument("--ladder", default="60",
                     help="rig --ladder value (default '60'; a single stage before the "
                          "final timeout screenshot is enough for this probe)")
    ap.add_argument("-v", "--verbose", action="store_true",
                     help="echo the full qemu-rig.sh stdout/stderr per PC")
    args = ap.parse_args()

    if not os.path.exists(QEMU_RIG):
        eprint(f"[ss-oracle-reach] ERROR: {QEMU_RIG} not found")
        return 1

    build_plugin_if_missing()

    results = []
    for pc_arg in args.pcs:
        results.append(run_one(pc_arg, args.timeout, args.ladder, args.verbose))

    print("")
    print("=== ss-oracle-reach verdicts ===")
    exit_code = 0
    for r in results:
        if r["ss_rom"] is not None:
            address_label = (
                f"Sheep ROM 0x{r['ss_rom']:08x} "
                f"(QEMU ROM 0x{r['virt']:08x})"
            )
        else:
            address_label = (
                f"raw 0x{r['virt']:08x} (no ROM rebase; not cross-rig portable)"
            )
        print(f"{address_label}: {r['verdict']} ({r['evidence']})")
        if r["verdict"] == "UNMEASURED":
            exit_code = 2
    return exit_code


if __name__ == "__main__":
    sys.exit(main())
