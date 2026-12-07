#!/usr/bin/env python3
"""NS_FP_TBSTORE_WATCH lane proof (#1937/#1959 step 3): one timestamp double, every lane.

WHY.  The watch's step-3 extension claims to see an 8-byte FP store or load on each lane that
can execute one, and native mode claims to do so WITHOUT declining the JIT's own store.  A
lane whose hook never fires would leave the rings silently empty on a real boot, and a silent
lane is exactly how #1937's writer could hide.  So this runs one tiny program -- build Q1c's
stamp 41ffb0ab 75a00000 in memory, then (one loop pass) lfd it and stfd/stfdx it back relative
to r1 -- through each engine, and requires the exit ring to name that engine and the exact PC,
EA, base register, base value and bits.

MODES (each run is its own process, armed and unarmed twins):
  native/cached       NS_TEST_HEX interpreter (decode-cache blocks)
  native/jit          NS_TEST_HEX with NS_TEST_JIT=1 (legacy block, native lfd/stfd + note)
  native/jit_bridge   the same with NS_JIT_SKIP_OPC=54 (stfd handed to the inline bridge)
  native/interp_range the same with NS_JIT_INTERP_RANGE over the program: #1959 step 3's
                      "interpret only the named writer" composes with native mode (the block
                      runs in the decode cache).  NS_JIT_INTERP_RANGE admits BLOCK START PCs,
                      so on a boot the range must cover the start of the writer's block.
  native/ijit         authority-dispatch fixture, NS_GUEST_INSTRUCTION_A64=1 (canonical block)
  native/interp       authority-dispatch fixture without A64 (ISI route -> do_interpret)
  decline/jit         the #1959 step-2 mode under the extension: both stfd forms reach the
                      watch through the bridge (lane jit_bridge), and lfd stays native and
                      unnoted (the jit lane has loads only in native mode).
Every armed run is paired with an unarmed run of the same mode: the REGDUMP lines must be
byte-identical (arming must not change any architectural result) and the unarmed run must
print no [FP-TBSTORE] line.  Native JIT modes must also report jit_native_sites > 0, the
native route LIVE, and jit_declined=0 (nothing declined).

NOT PROVEN HERE.  ijit_bridge (a canonical block deopting a DR=1 data access to the bridge)
needs a published VM shadow, which no offline fixture has; it shares the bridge-tag emission
with jit_bridge and differs only by the lane immediate.  T1/T2 are unit-tested
(test_ns_fp_tbstore_watch) and need a guest to fire.
"""

import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BINARY = ROOT / "src/Unix/SheepShaver"
HEX_PREFS = ROOT / "e2e/config/test.prefs.template"
PROLOGUE = ["3c6041ff", "6063b0ab", "3c8075a0", "9061ff00", "9081ff04"]
# One pass: lfd f1,-0x100(r1); stfd f1,0x1a0(r1); li r5,0x1a8; stfdx f1,r1,r5; bdnz -> lfd.
LOOP = ["c821ff00", "d82101a0", "38a001a8", "7c212dae", "4200fff0"]
# NS_TEST_HEX: ctr = 1 via lis/ori r6 + mtctr.  The fixture seeds r6 itself.
WORDS = PROLOGUE + ["3cc00000", "60c60001", "7cc903a6"] + LOOP
FIXTURE_WORDS = PROLOGUE + ["7cc903a6"] + LOOP + ["18000001"]
STAMP = "41ffb0ab75a00000"
# Byte offsets of the three 8-byte FP accesses (lfd, stfd, stfdx) within each program.
HEX_OFFS = (8 * 4, 9 * 4, 11 * 4)
FIX_OFFS = (6 * 4, 7 * 4, 9 * 4)
HEX_BASE = 0x10004000          # NS_TEST_HEX code (NS_JIT_DEBUG_PC convention)
FIXTURE_BASE = 0x10012120      # authority-dispatch EA

REC = re.compile(r"^\[FP-TBSTORE\] (W|L) #\d+ t_ms=\d+ lane=(\S+) kind=(\S+) pc=([0-9a-f]{8}) "
                 r"lr=[0-9a-f]{8} base=r(\d+)(?:\(stack\))? base_val=([0-9a-f]{8}|UNKNOWN) "
                 r"form=(\S+) ea=([0-9a-f]{8}) bits=([0-9a-f]{16}) ")


def clean_env():
    return {k: v for k, v in os.environ.items() if not k.startswith("NS_")}


def run(tag, env, prefs, workdir):
    log = workdir / (tag + ".log")
    with log.open("w") as out:
        rc = subprocess.run([str(BINARY), "--config", str(prefs)], env=env, stdout=out,
                            stderr=subprocess.STDOUT, timeout=60, check=False).returncode
    return rc, log.read_text()


def regdump(text):
    return [l for l in text.splitlines() if l.startswith("REGDUMP:")]


def ring(text):
    """Exit-report ring records only (the report prints `why=exit`)."""
    out, in_exit = [], False
    for line in text.splitlines():
        if line.startswith("[FP-TBSTORE] RING "):
            in_exit = "why=exit" in line
            continue
        m = REC.match(line) if in_exit else None
        if m:
            out.append(m.groups())
    return out


def lane_line(text, lane):
    m = re.search(r"^\[FP-TBSTORE\] LANE %s stores_seen=(\d+) stores_matched=(\d+) "
                  r"loads_seen=(\d+) loads_matched=(\d+) .*witness=(\S+)" % re.escape(lane),
                  text, re.M)
    return tuple(int(x) for x in m.groups()[:4]) + (m.group(5),) if m else None


def field(text, pattern):
    m = re.search(pattern, text, re.M)
    return m.group(1) if m else None


def check_mode(name, base_env, expect_lanes, code_base, offs, prefs, workdir, failures,
               native=True):
    """expect_lanes: (lfd lane or None, stfd lane, stfdx lane); offs: their byte offsets."""
    lfd_off, stfd_off, stfdx_off = offs
    expect = {lfd_off: (expect_lanes[0], "load", "D"), stfd_off: (expect_lanes[1], "store", "D"),
              stfdx_off: (expect_lanes[2], "store", "X")}
    armed_env = dict(base_env, NS_FP_TBSTORE_WATCH="1",
                     NS_FP_TBSTORE_MODE="native" if native else "decline")
    rc_a, armed = run(name + "-armed", armed_env, prefs, workdir)
    rc_u, unarmed = run(name + "-unarmed", base_env, prefs, workdir)
    tag = "FPTB-NATIVE %s" % name
    if rc_a != 0 or rc_u != 0:
        failures.append("%s exit armed=%d unarmed=%d" % (tag, rc_a, rc_u))
        return
    if "[FP-TBSTORE] ARMED-CAPTURE mode=%s " % ("native" if native else "decline") not in armed:
        failures.append(tag + " no ARMED-CAPTURE receipt for the mode")
        return
    if "[FP-TBSTORE]" in unarmed:
        failures.append(tag + " unarmed run printed [FP-TBSTORE]")
    ra, ru = regdump(armed), regdump(unarmed)
    if len(ra) != 1 or ra != ru:
        failures.append("%s REGDUMP differs armed vs unarmed (%d/%d lines)" % (tag, len(ra), len(ru)))
    recs = ring(armed)
    lanes_seen = set()
    for off, (lane, kind, form) in sorted(expect.items()):
        pc = "%08x" % (code_base + off)
        hits = [r for r in recs if r[3] == pc]
        if lane is None:
            if hits:
                failures.append("%s unexpected record at pc=%s: %s" % (tag, pc, hits[0]))
            continue
        if not hits:
            failures.append("%s no ring record at pc=%s (expected lane=%s)" % (tag, pc, lane))
            continue
        for r in hits:
            _, r_lane, r_kind, _, r_ra, r_base, r_form, r_ea, r_bits = r
            ok = (r_lane == lane and r_kind == kind and r_form == form and r_ra == "1" and
                  r_bits == STAMP and r_base != "UNKNOWN")
            if ok:
                ea, base = int(r_ea, 16), int(r_base, 16)
                want = {lfd_off: base - 0x100, stfd_off: base + 0x1a0,
                        stfdx_off: base + 0x1a8}[off] & 0xffffffff
                ok = ea == want
            if not ok:
                failures.append("%s wrong record at pc=%s: %s (want lane=%s kind=%s form=%s)"
                                % (tag, pc, r, lane, kind, form))
        lanes_seen.add(lane)
        # The store also reached the step-2 recorder: its PC is in the TB-store PC table.
        if kind == "store" and not re.search(r"^\[FP-TBSTORE\] PC %s op=" % pc, armed, re.M):
            failures.append("%s store pc=%s missing from the [FP-TBSTORE] PC table" % (tag, pc))
    for lane in lanes_seen:
        ll = lane_line(armed, lane)
        if not ll or ll[4] != "LIVE":
            failures.append("%s lane %s witness not LIVE: %s" % (tag, lane, ll))
    sites = field(armed, r"CAPTURE why=exit .* jit_native_sites=(\d+)")
    declined = field(armed, r"SUMMARY .* jit_declined=(\d+)")
    native_route = field(armed, r"^\[FP-TBSTORE\] ROUTE native .*witness=(\S+)")
    if native and ("jit" in lanes_seen or "ijit" in lanes_seen):
        if not sites or int(sites) == 0:
            failures.append("%s jit_native_sites=%s (want > 0)" % (tag, sites))
        if native_route != "LIVE":
            failures.append("%s ROUTE native witness=%s (want LIVE)" % (tag, native_route))
    if native and declined != "0":
        failures.append("%s jit_declined=%s in native mode (want 0)" % (tag, declined))
    if not native and (sites is None or int(sites) != 0):
        failures.append("%s decline mode emitted native notes: jit_native_sites=%s" % (tag, sites))
    print("%s: %d ring records; lanes %s; jit_native_sites=%s jit_declined=%s; "
          "REGDUMP armed==unarmed: %s"
          % (tag, len(recs), ",".join(sorted(lanes_seen)), sites, declined,
             ra == ru and len(ra) == 1))


def main():
    if os.uname().machine not in ("arm64", "aarch64"):
        print("METRIC fptb_native=skipped reason=requires_native_arm64")
        return 0
    if not BINARY.is_file():
        print("FPTB-NATIVE FAIL missing_binary")
        return 1
    workdir = Path(tempfile.mkdtemp(prefix="ns-fptb-native-"))
    failures = []
    hex_env = dict(clean_env(), NS_TEST_HEX=" ".join(WORDS), NS_TEST_DUMP="1")
    jit_env = dict(hex_env, NS_TEST_JIT="1")
    check_mode("cached", hex_env, ("cached",) * 3, HEX_BASE, HEX_OFFS, HEX_PREFS, workdir,
               failures)
    check_mode("jit", jit_env, ("jit",) * 3, HEX_BASE, HEX_OFFS, HEX_PREFS, workdir, failures)
    check_mode("jit_bridge", dict(jit_env, NS_JIT_SKIP_OPC="54"), ("jit", "jit_bridge", "jit"),
               HEX_BASE, HEX_OFFS, HEX_PREFS, workdir, failures)
    check_mode("interp_range",
               dict(jit_env, NS_JIT_INTERP_RANGE="%08x-%08x" % (HEX_BASE, HEX_BASE + 0x100)),
               ("cached",) * 3, HEX_BASE, HEX_OFFS, HEX_PREFS, workdir, failures)
    check_mode("decline-jit", jit_env, (None, "jit_bridge", "jit_bridge"), HEX_BASE, HEX_OFFS,
               HEX_PREFS, workdir, failures, native=False)
    prefs = workdir / "fixture.prefs"
    prefs.write_text("machine newworld\nnogui true\nnosound true\nnocdrom true\n"
                     "noclipconversion true\nramsize 16777216\n")
    fixture_env = dict(clean_env(), SDL_VIDEODRIVER="dummy",
                       NS_TEST_HEX=" ".join(FIXTURE_WORDS),
                       NS_TEST_INSTRUCTION_MMU="authority-dispatch",
                       NS_TEST_INSTRUCTION_MMU_OUT=str(workdir / "sidecar"),
                       NS_TEST_AUTHORITY_STFD="1", NS_GUEST_INSTRUCTION_MMU="1",
                       NS_TEST_DUMP="1", NS_USE_JIT="1",
                       NS_JIT_DEBUG_PC="%08x" % FIXTURE_BASE, NS_IJIT_CACHE="0",
                       NS_MACHINE="newworld")
    # The fixture requires NS_TEST_JIT=1 exactly with A64 and unset without it.
    check_mode("ijit", dict(fixture_env, NS_TEST_JIT="1", NS_GUEST_INSTRUCTION_A64="1"),
               ("ijit",) * 3, FIXTURE_BASE, FIX_OFFS, prefs, workdir, failures)
    check_mode("interp", fixture_env, ("interp",) * 3, FIXTURE_BASE, FIX_OFFS, prefs, workdir,
               failures)
    print("ARTIFACTS=" + str(workdir))
    if failures:
        for f in failures:
            print("FPTB-NATIVE FAIL " + f)
        print("METRIC fptb_native=0 failures=%d" % len(failures))
        return 1
    print("METRIC fptb_native=1 lanes=cached,jit,jit_bridge,ijit,interp "
          "composes=interp_range decline=jit_bridge unproven=ijit_bridge(needs a published VM shadow)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
