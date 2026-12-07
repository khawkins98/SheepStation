#!/usr/bin/env python3
"""Unit tests for ns-load-ab (#1938 acceptance harness, #1608 stimulus).

WHY THESE EXIST.  The harness scores whether host load changes a guest outcome.  Three things
must hold for that score to mean anything, and each has a test class here:
  1. It reads the right thing from real logs.  The classifier fixtures are excerpts of retained
     boot.logs (VM-off [READY], VM-on [READY] with $AF0 0002, VM-on bomb before [SYSV], a host
     SIGSEGV, a NS_VIRT_TICK arm), and the $AF0 offset is checked against real exit-dump bytes.
  2. It refuses rather than scores when the arm is not what the plan says: env that never
     reached the launch record (the #1938 amendment-2 bug), a missing RTC pin, a stimulus that
     never applied or did not bite, a wall timeout.
  3. Its stressors never leave damage: every SIGSTOP path ends in SIGCONT (normal stop, error
     inside the loop, the atexit/signal path, and the guardian when the harness is SIGKILLed),
     and every CPU worker is reaped.  A stopped emulator left behind is the severe failure.
They say nothing about whether any real stressor changes any real guest outcome.
"""
from __future__ import annotations

import importlib.machinery
import importlib.util
import json
import os
import select
import signal
import subprocess
import sys
import tempfile
import textwrap
import threading
import time
import types
import unittest
from pathlib import Path
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
# #2081: keep every test off the real bin-store (/Users/Shared/macemu does not exist on CI).
# Set before the module loads, because DEFAULT_BIN_STORE is read at import.
_BIN_STORE_TMP = tempfile.TemporaryDirectory(prefix="ns-bin-store-test-")
os.environ["NS_BIN_STORE"] = _BIN_STORE_TMP.name
_loader = importlib.machinery.SourceFileLoader("ns_load_ab", str(HERE / "ns-load-ab"))
_spec = importlib.util.spec_from_loader("ns_load_ab", _loader)
ab = importlib.util.module_from_spec(_spec)
sys.modules["ns_load_ab"] = ab   # dataclasses resolve string annotations through sys.modules
_loader.exec_module(ab)
FIX = HERE / "fixtures" / "ns-load-ab"


def fixture(name: str) -> dict:
    return ab.parse_boot_log((FIX / name).read_text())


def lease_checker(run_dir: Path):
    """Offline stand-in with exact_lease_identity()'s contract (numeric emu_pid and start,
    rundir byte-equal to the directory read), so these tests do not import the e2e stack."""
    kv = ab.read_kv(Path(run_dir).parents[1] / "lease")
    if (not (kv.get("emu_pid") or "").isdigit() or not (kv.get("start") or "").isdigit()
            or kv.get("rundir") != str(run_dir)):
        raise RuntimeError("slot lease lacks one exact PID/start/run identity")
    return int(kv["emu_pid"]), f"{kv['start']}:{Path(run_dir).name}"


def spawn_target() -> subprocess.Popen:
    """Start a sleeper and return once it is running its own code (#2063).

    A SIGSTOP sent while the new process was still starting up was sometimes
    lost on macOS: the target never stopped, and the guardian tests read that
    as a SIGCONT (seen 1 in 60 in isolation, more often in the full file).
    Waiting for its first line orders every later signal after start-up.
    """
    proc = subprocess.Popen(
        [sys.executable, "-c", "import time\nprint('ready', flush=True)\nwhile True: time.sleep(0.05)"],
        stdout=subprocess.PIPE, text=True)
    try:
        ready = _read_line_bounded(proc.stdout, HANG_S).strip()
    except BaseException:
        proc.kill()
        proc.wait(timeout=30)
        raise
    if ready != "ready":
        proc.kill()
        proc.wait(timeout=30)
        raise RuntimeError("target sleeper did not start")
    proc.stdout.close()
    return proc


def is_stopped(pid: int) -> bool:
    return ab.process_state(pid).startswith("T")


# Hang-only bound for every positive wait in this file (#2063). A wait returns as
# soon as its event is seen, so a healthy run never spends it; it only turns a
# real hang into a failure. The old 2-10 s bounds were scheduling assumptions:
# under `taskpolicy -b` on a loaded host a fresh Python guardian took longer
# than that to start, and the test failed with the code correct.
HANG_S = 120.0


def _read_line_bounded(stream, timeout_s: float = HANG_S) -> str:
    """Read one line from a pipe FD under a monotonic deadline without TextIO over-read."""
    fd = stream.fileno()
    buf = bytearray()
    deadline = time.monotonic() + timeout_s
    while True:
        left = deadline - time.monotonic()
        if left <= 0:
            raise TimeoutError(
                f"pipe read timed out after {timeout_s:g}s (partial={bytes(buf)!r})"
            )
        ready, _, _ = select.select([fd], [], [], left)
        if not ready:
            raise TimeoutError(
                f"pipe read timed out after {timeout_s:g}s (partial={bytes(buf)!r})"
            )
        chunk = os.read(fd, 1)
        if not chunk:
            break
        buf.extend(chunk)
        if chunk == b"\n":
            break
    return bytes(buf).decode(errors="replace")


class VmArmAdmission(unittest.TestCase):
    """Offline source/route checks; no guest boot or proprietary media is needed."""

    def check(self, mode, record_on, vm_off, offerr="0", image_matches=True, rc=0):
        with tempfile.TemporaryDirectory() as d:
            source = Path(d) / "source.dsk"
            source.write_bytes(b"fixture")
            image = source if image_matches else Path(d) / "wrong.dsk"
            if not image_matches:
                image.write_bytes(b"fixture")
            calls = [subprocess.CompletedProcess([], 0,
                     "ata_image=" + str(source) + "\nenv=NS_M18_GUEST_VM_OFF=" + vm_off + "\n", ""),
                     subprocess.CompletedProcess([], rc, json.dumps({
                         "vm_on": record_on,
                         "vm_record": (b"\0\0" + (1 if record_on else 2).to_bytes(2, "big")
                                       + bytes(34)).hex(), "verdict": "fixture"}) if rc == 0
                         else "NO RECORD", "")]
            with patch.object(ab.subprocess, "run", side_effect=calls):
                return ab.admit_vm_arm(mode, image, "fixture", [ab.Arm(
                    0, 1, "Q", "arm-Q1", 10, {"NS_M18_VM_OFF_VMOFFERR": offerr})])

    def test_three_explicit_states(self):
        for mode, record_on, vm_off in (("guest-on", True, "0"),
                                        ("guest-off", False, "0"),
                                        ("forced-stub", True, "1")):
            with self.subTest(mode=mode):
                self.assertEqual(self.check(mode, record_on, vm_off)["mode"], mode)

    def test_refuses_mismatched_or_missing_record_and_route(self):
        for args in (("guest-off", True, "0"), ("guest-on", False, "0"),
                     ("guest-off", False, "1"), ("forced-stub", True, "0")):
            with self.subTest(args=args), self.assertRaises(ab.Harness):
                self.check(*args)
        with self.assertRaisesRegex(ab.Harness, "unreadable or absent"):
            self.check("guest-on", True, "0", rc=3)
        with self.assertRaisesRegex(ab.Harness, "not profile ATA source"):
            self.check("guest-on", True, "0", image_matches=False)
        with self.assertRaisesRegex(ab.Harness, "route"):
            self.check("guest-on", True, "0", offerr="1")


def wait_exit(proc: subprocess.Popen, timeout=HANG_S):
    """Return the exit status once ``proc`` exits, or None after the hang bound."""
    try:
        return proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        return None


def wait_until(pred, timeout=HANG_S, step=0.02) -> bool:
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if pred():
            return True
        time.sleep(step)
    return pred()


class ConditionGrammar(unittest.TestCase):
    def test_stop_first_order_and_fraction(self):
        c = ab.parse_condition("sigstop:80/20")
        self.assertEqual((c.kind, c.stop_ms, c.run_ms, c.name), ("sigstop", 80, 20, "S"))
        self.assertIn("stopped 80%", c.describe())

    def test_named_options(self):
        c = ab.parse_condition("S2=sigstop:50/50,after=marker:sel7,window=60,timeout=360")
        self.assertEqual(c.name, "S2")
        self.assertEqual(c.after, "marker:" + ab.SEL7_MARKER)
        self.assertEqual((c.window_s, c.timeout_s), (60.0, 360))
        self.assertEqual(ab.parse_condition("sigstop:10/40,after=delay:30").after, "delay:30")

    def test_cpu(self):
        c = ab.parse_condition("L=cpu:12,lead=60,bite=load.during_max>=8")
        self.assertEqual((c.workers, c.lead_s, c.bite), (12, 60.0, "load.during_max>=8"))
        self.assertGreater(ab.parse_condition("cpu:perf").workers, 0)

    def test_refusals(self):
        for bad in ("sigstop:0/20", "sigstop:80", "cpu:0", "cpu:x", "quiet:1", "loud",
                    "sigstop:80/20,after=later", "cpu:2,window=5", "quiet,bite=stim.x",
                    "sigstop:1/1,timeout=-5"):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                ab.parse_condition(bad)

    def test_env_is_one_assignment(self):
        self.assertEqual(ab.parse_env_assignment("NS_VIRT_TICK=icount"), ("NS_VIRT_TICK", "icount"))
        self.assertEqual(ab.parse_env_assignment("P=/a b/c d"), ("P", "/a b/c d"))
        with self.assertRaises(ValueError):   # the #1938 amendment-2 bug class
            ab.parse_env_assignment("NS_DETLOG=detlog.bin NS_RTC_EPOCH=1")


class Plan(unittest.TestCase):
    def conds(self):
        return [ab.parse_condition("quiet"), ab.parse_condition("sigstop:50/50,timeout=360"),
                ab.parse_condition("cpu:2")]

    def test_interleaved_order_labels_timeouts(self):
        conds = self.conds()
        conds[1].env["NS_VIRT_TICK"] = "icount"
        arms = ab.build_plan(conds, 2, "p", 300, {"NS_RTC_EPOCH": "1"})
        self.assertEqual([a.label for a in arms], ["p-Q1", "p-S1", "p-L1", "p-Q2", "p-S2", "p-L2"])
        self.assertEqual([a.timeout_s for a in arms], [300, 360, 300] * 2)
        self.assertEqual(arms[1].env, {"NS_RTC_EPOCH": "1", "NS_VIRT_TICK": "icount"})
        self.assertEqual(arms[0].env, {"NS_RTC_EPOCH": "1"})
        self.assertEqual(len({a.label for a in arms}), len(arms))

    def test_blocked_and_abba(self):
        c = self.conds()[:2]
        self.assertEqual([a.label for a in ab.build_plan(c, 2, "p", 1, {}, "blocked")],
                         ["p-Q1", "p-Q2", "p-S1", "p-S2"])
        self.assertEqual([a.label for a in ab.build_plan(c, 2, "p", 1, {}, "abba")],
                         ["p-Q1", "p-S1", "p-S2", "p-Q2"])

    def test_host_hygiene_mode_uses_every_planned_arm(self):
        loaded = [ab.parse_condition("Q=quiet,clean=0"), ab.parse_condition("L=cpu:1")]
        mixed = [ab.parse_condition("Q=quiet"), ab.parse_condition("L=cpu:1")]
        self.assertEqual(ab.host_hygiene_mode(loaded, ab.build_plan(loaded, 2, "p", 1, {})),
                         "outcome-only")
        self.assertEqual(ab.host_hygiene_mode(mixed, ab.build_plan(mixed, 2, "p", 1, {})),
                         "clean-cell-protected")
        # A later clean cell needs protection across preceding arms and gaps.
        late = [ab.parse_condition("Q=quiet,clean=0"), ab.parse_condition("L=cpu:1,clean=1")]
        self.assertEqual(ab.host_hygiene_mode(late, ab.build_plan(late, 2, "p", 1, {})),
                         "clean-cell-protected")

    def test_refuses_single_condition_and_duplicates(self):
        with self.assertRaises(ValueError):
            ab.build_plan([ab.parse_condition("quiet")], 2, "p", 1, {})
        with self.assertRaises(ValueError):
            ab.build_plan([ab.parse_condition("quiet"), ab.parse_condition("Q=cpu:1")], 2, "p", 1, {})

    def test_pinned_prefs(self):
        out = ab.pinned_prefs("rom x\n# c\nnosound false\nether slirp\nseriala /dev/x\n"
                              "autorepair true\nvncserver true\n")
        self.assertEqual(out, "rom x\nvncserver true\nnosound true\nautorepair false\n")

    def test_profile_prefs_template_follows_inherit(self):
        self.assertIsNone(ab.profile_prefs_template("heavy-finder-v0227"))
        t = ab.profile_prefs_template("heavy-finder-v0227-vmon")
        self.assertEqual(t.name, "visual-park-v0227.prefs")
        self.assertTrue(t.is_file())

    def test_dry_run_prints_plan_and_launches_nothing(self):
        r = subprocess.run([sys.executable, str(HERE / "ns-load-ab"), "--recipe", "vmoff-finder",
                            "--condition", "quiet", "--condition", "sigstop:80/20,window=60",
                            "--dry-run", "--label-prefix", "t"], capture_output=True, text=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("t-S2", r.stdout)
        self.assertIn("stopped 80%", r.stdout)
        self.assertIn("NS_RTC_EPOCH=3061152000", r.stdout)
        self.assertIn("autorepair false", r.stdout)

    def test_long_timeout_needs_convergence_rung(self):
        r = subprocess.run([sys.executable, str(HERE / "ns-load-ab"), "--recipe", "vmon-finder",
                            "--condition", "quiet", "--condition", "cpu:1", "--dry-run"],
                           capture_output=True, text=True, timeout=120)
        self.assertEqual(r.returncode, 2)
        self.assertIn("CONVERGENCE RUN", r.stderr)

    def test_installer_recipe_resolution(self):
        argv = [sys.executable, str(HERE / "ns-load-ab"), "--recipe", "newworld-e2e-v0228",
                "--condition", "Q=quiet", "--condition", "L=cpu:1", "--dry-run",
                "--sheep", "/no-sheep-needed-for-dry-run"]
        r = subprocess.run(argv, capture_output=True, text=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("profile=newworld-e2e-v0228", r.stdout)
        self.assertIn("per-run iso-922 ATA wrapper", r.stdout)
        self.assertEqual(r.stdout.count("NS_M18_GUEST_VM_OFF=1"), 4)
        self.assertIn("rom @asset:rom-newworld-922@", r.stdout)
        self.assertIn("cdrom @asset:iso-922@", r.stdout)
        for extra, error in (
            (["--profile", "heavy-finder-v0227"], "requires --profile newworld-e2e-v0228"),
            (["--env", "NS_M18_GUEST_VM_OFF=0"], "requires NS_M18_GUEST_VM_OFF=1"),
            (["--cond-env", "L", "NS_M18_GUEST_VM_OFF=0"], "requires NS_M18_GUEST_VM_OFF=1"),
            (["--cond-env", "L", "NS_M18_DISK_ISO=/other.iso"], "Conflicting selectors"),
            (["--vm-arm", "guest-off", "--vm-image", "/other.dsk"], "authored ATA sources"),
        ):
            with self.subTest(extra=extra):
                r = subprocess.run(argv + extra, capture_output=True, text=True, timeout=120)
                self.assertEqual(r.returncode, 2, r.stderr)
                self.assertIn(error, r.stderr)

    def test_installer_refuses_unresolved_iso_before_evidence_or_boot(self):
        with tempfile.TemporaryDirectory() as d:
            evidence = Path(d) / "evidence"
            argv = ["--recipe", "newworld-e2e-v0228", "--condition", "Q=quiet",
                    "--condition", "L=cpu:1", "--evidence", str(evidence)]
            with patch.object(ab, "sh", return_value=subprocess.CompletedProcess(
                    [], 1, "/wrong.iso\n", "asset hash mismatch")) as run:
                self.assertEqual(ab.main(argv), 2)
            run.assert_called_once_with([str(ab.DEFAULT_SHEEP), "resolve", "iso-922"])
            self.assertFalse(evidence.exists())

    def test_outcome_only_plan_names_unqualified_timing(self):
        r = subprocess.run([sys.executable, str(HERE / "ns-load-ab"), "--recipe", "vmoff-finder",
                            "--condition", "quiet,clean=0", "--condition", "cpu:1",
                            "--dry-run"], capture_output=True, text=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("host hygiene: outcome-only", r.stdout)
        self.assertIn("timing-band acceptance UNMEASURED", r.stdout)

    def test_matrix_lease_only_when_plan_contains_clean_cell(self):
        class StopBeforeBoot(Exception):
            pass

        with tempfile.TemporaryDirectory() as d:
            base = ["--profile", "heavy-finder-v0227", "--binary", sys.executable,
                    "--evidence", d, "--condition", "Q=quiet,clean=0"]
            for second, expected in (("L=cpu:1", False), ("L=cpu:1,clean=1", True)):
                with self.subTest(second=second), patch.object(ab, "load_identity_checker",
                                                         return_value=lambda _: None), \
                     patch.object(ab.Runner, "run", side_effect=StopBeforeBoot), \
                     patch.object(ab.MatrixMeasurementLease, "acquire") as acquire:
                    with self.assertRaises(StopBeforeBoot):
                        ab.main(base + ["--condition", second])
                    self.assertEqual(acquire.called, expected)
                    meta_mode = "clean-cell-protected" if expected else "outcome-only"
                    self.assertIn(f"host hygiene: {meta_mode}",
                                  (Path(d) / "plan.txt").read_text())


class ClassifierOnRealLogs(unittest.TestCase):
    W_OK = {"exit": 0, "timed_out": False}

    def cls(self, obs, **kw):
        base = dict(wrapper=self.W_OK, harness_errors=[], stim=None, cond=None, af0_dump=None,
                    harness_stopped=False)
        base.update(kw)
        return ab.classify_arm(obs, **base)

    def test_vmoff_ready(self):
        obs = fixture("vmoff-ready-c2.log")
        self.assertEqual(obs["ready_ticks"], 7244)
        self.assertTrue(obs["rtc_epoch_armed"])
        self.assertEqual(obs["rate_health"]["overall_blocks_per_s"], 1913624)
        self.assertEqual(obs["detlog"]["end"], "BUDGET")
        o = self.cls(obs, af0_dump="ffff", expect_env={"NS_RTC_EPOCH": "3061152000"},
                     launch_env={"NS_RTC_EPOCH": "3061152000"})
        self.assertEqual(o["status"], "SCORED")
        self.assertEqual(o["outcome_key"], "READY|fault=-|dserr=-")
        self.assertEqual(o["exit_reason"], "detlog-budget:records")   # pre-#2003 line: no kind=
        self.assertEqual(o["ended_by"], "detlog-budget:records")

    def test_vmon_ready_then_af0_0002(self):
        o = self.cls(fixture("vmon-q1b-ready-af0-0002.log"))
        self.assertEqual((o["milestone"], o["ticks_at_ready"], o["sysv"]), ("READY", 29152, "0x0922"))
        # RESULT.md: "$AF0 goes 0000 -> 0002 at ~495 s, flips 0000/0002 until ~498.4 s".
        self.assertEqual(o["af0_transitions"],
                         ["0000", "ffff", "0000", "0002", "0000", "0002", "0000", "0002"])
        self.assertEqual(o["af0_final"], "0002")
        self.assertEqual(o["af0_source"], "ui-auth-last-sample")
        self.assertEqual(o["outcome_key"], "READY|fault=-|dserr=0002")

    def test_vmon_bomb_before_sysv(self):
        o = self.cls(fixture("vmon-q1c-bomb-before-sysv.log"), wrapper={"exit": 0, "timed_out": True})
        self.assertEqual(o["milestone"], "NONE")
        self.assertEqual(o["af0_transitions"], ["0000", "ffff", "0002"])
        self.assertEqual(o["dserr"], "0002")
        # A drawn bomb that sits until the wall timeout is a terminal guest outcome, not censored.
        self.assertFalse(o["censored"])
        self.assertEqual(o["status"], "SCORED")

    def test_sigsegv(self):
        o = self.cls(fixture("sigsegv-i2.log"), wrapper={"exit": 70, "timed_out": False})
        self.assertEqual((o["fault"], o["fault_detail"]), ("SIGSEGV", "ea 0x440098000053"))
        self.assertEqual(o["exit_reason"], "host-fault:SIGSEGV")

    def test_vtick_report(self):
        obs = fixture("vmoff-vtick-v1.log")
        self.assertTrue(obs["virt_tick_armed"])
        self.assertEqual(obs["virt_tick_report"]["delivered"], "14117")
        self.assertEqual(obs["ready_ticks"], 2613)

    def test_armed_banner_is_not_a_fault(self):
        obs = ab.parse_boot_log("[FATAL-EXIT-DUMPS] ARMED (#1620 T8): a [GUEST-DATA-MMU] FATAL runs x\n")
        self.assertIsNone(obs["fault"])
        obs = ab.parse_boot_log("[GUEST-DATA-MMU] FATAL pc=3f975e14 op=7c6060ce composite=3 reject=8\n")
        self.assertEqual(obs["fault"], "GUEST-DATA-MMU-FATAL")

    def test_af0_from_real_exit_dump_offset(self):
        # Bytes 0xAF0..0xAFF are real (Q1c exit dump, i1760-census-20260923); the rest is
        # zeroed.  RESULT.md read 0002 there, matching Q1c's UI-AUTH samples.
        self.assertEqual(ab.read_af0_from_ramdump(FIX / "q1c-ram-at-exit-head-0000-0aff.bin"), "0002")
        self.assertIsNone(ab.read_af0_from_ramdump(FIX / "missing.bin"))

    def test_dump_value_wins_over_samples_and_ffff_is_not_an_error(self):
        o = self.cls(fixture("vmon-q1b-ready-af0-0002.log"), af0_dump="ffff")
        self.assertEqual((o["af0_final"], o["af0_source"], o["dserr"]), ("ffff", "exit-ramdump", None))

    def test_env_that_never_landed_is_fatal_harness(self):
        o = self.cls(fixture("vmoff-ready-c2.log"), expect_env={"NS_DETLOG": "detlog.bin"},
                     launch_env={"NS_DETLOG": "detlog.bin NS_RTC_EPOCH=1"})
        self.assertEqual(o["status"], "FATAL-HARNESS")
        self.assertTrue(any("did not reach the launch record" in e for e in o["errors"]))

    def test_missing_rtc_pin_is_fatal_harness(self):
        o = self.cls(fixture("vmon-q1b-ready-af0-0002.log"), expect_env={"NS_RTC_EPOCH": "1"},
                     launch_env={"NS_RTC_EPOCH": "1"})
        self.assertEqual(o["status"], "FATAL-HARNESS")

    def test_config_fatal_is_harness(self):
        o = self.cls(ab.parse_boot_log("[VIRT-TICK] FATAL NS_VIRT_TICK=bogus is not recognised\n"))
        self.assertEqual(o["status"], "FATAL-HARNESS")

    def test_timeout_policy(self):
        obs = ab.parse_boot_log("[SYSV] osVersion=0x0921 (9.2.1)\n")
        w = {"exit": 0, "timed_out": True}
        o = self.cls(obs, wrapper=w)
        self.assertEqual(o["status"], "FATAL-HARNESS")
        self.assertIn("TIMEOUT-CENSORED", " ".join(o["errors"]))
        o = self.cls(obs, wrapper=w, timeout_policy="censored")
        self.assertEqual((o["status"], o["censored"]), ("CENSORED", True))
        # The harness's own stop after [READY] is not a wall timeout.
        o = self.cls(fixture("vmoff-ready-c2.log"), wrapper=w, harness_stopped=True)
        self.assertEqual((o["status"], o["exit_reason"]), ("SCORED", "harness-stop-after-ready"))

    def test_stimulus_not_applied_is_fatal_harness(self):
        obs = fixture("vmoff-ready-c2.log")
        o = self.cls(obs, stim={"kind": "sigstop", "triggered": False, "cycles": 0,
                                "end_reason": "trigger-never-seen"})
        self.assertEqual(o["status"], "FATAL-HARNESS")
        o = self.cls(obs, stim={"kind": "cpu", "workers": 2, "alive_after_stop": [123]})
        self.assertEqual(o["status"], "FATAL-HARNESS")

    def test_bite_rule_hook(self):
        obs = ab.parse_boot_log((FIX / "vmoff-ready-c2.log").read_text()
                                + "[GCLK] REPORT mode=cpu ratio=0.42 host_ns=1 guest_ns=2\n")
        self.assertEqual(obs["gclk"]["ratio"], "0.42")
        stim = {"kind": "sigstop", "triggered": True, "cycles": 10, "stopped_fraction": 0.5}
        bit = self.cls(obs, stim=stim, cond=ab.parse_condition("sigstop:50/50,bite=gclk.ratio<0.9"))
        self.assertEqual((bit["status"], bit["bite"]), ("SCORED", True))
        nobite = self.cls(obs, stim=stim, cond=ab.parse_condition("sigstop:50/50,bite=gclk.ratio<0.1"))
        self.assertEqual(nobite["status"], "FATAL-HARNESS")
        self.assertIn("did not bite", " ".join(nobite["errors"]))
        absent = self.cls(fixture("vmoff-ready-c2.log"), stim=stim,
                          cond=ab.parse_condition("sigstop:50/50,bite=gclk.ratio<0.9"))
        self.assertIn("cannot be evaluated", " ".join(absent["errors"]))
        own = self.cls(obs, stim=stim, cond=ab.parse_condition("sigstop:50/50,bite=stim.stopped_fraction>=0.4"))
        self.assertEqual(own["status"], "SCORED")

    def test_tick_health_domains(self):
        # #1938: both [TICK-HEALTH] domain lines are parsed (last wins) and reach the receipt,
        # so a bite rule can require REAL-time lateness under an armed guest clock.
        line = ("[TICK-HEALTH] domain={d} clock=clamp late_mean_us={m} late_max_us={x} "
                "late_p50_us<=64 late_p90_us<=128 late_p99_us<=256 late_p999_us<=512 "
                "late_over_1ms=1 late_over_5ms=1 late_over_16ms={o} late_over_50ms=0 "
                "early=0 wake_ups=100\n")
        obs = ab.parse_boot_log((FIX / "vmoff-ready-c2.log").read_text()
                                + line.format(d="paced", m="9.0", x="99", o=9)
                                + line.format(d="host", m="9.0", x="99", o=9)
                                + line.format(d="paced", m="12.0", x="120", o=0)
                                + line.format(d="host", m="850.5", x="40120", o=3))
        self.assertEqual(obs["tick_host"]["late_max_us"], "40120")
        self.assertEqual(obs["tick_paced"]["late_over_16ms"], "0")
        self.assertEqual(obs["tick_host"]["clock"], "clamp")
        stim = {"kind": "sigstop", "triggered": True, "cycles": 10, "stopped_fraction": 0.5}
        o = self.cls(obs, stim=stim,
                     cond=ab.parse_condition("sigstop:50/50,bite=tickhost.late_over_16ms>0"))
        self.assertEqual((o["status"], o["bite"]), ("SCORED", True))
        self.assertEqual(o["stimulus_receipt"]["tickpaced.late_max_us"], "120")
        self.assertIsNone(ab.parse_boot_log(
            (FIX / "vmoff-ready-c2.log").read_text())["tick_host"])

    def test_gclk_milestone_and_work_receipts(self):
        # #1981 round 2: the at-[READY] receipt is kept separately from the last-wins exit one,
        # and the lane/work line (no ratio=) is parsed into its own record.
        obs = ab.parse_boot_log((FIX / "vmoff-ready-c2.log").read_text()
                                + "[GCLK] guest_s=17.0 wall_s=18.0 cpu_s=16.0 nap_s=1.0 ratio=1.06 when=READY\n"
                                + "[GCLK] mode=work units=900 ns_per_unit=jit:1,cached:1,ijit:1,interp:1 "
                                  "work_s=15.9 ceiling=shadow ceiling_hits=3 lead_max_ms=0.0 "
                                  "lanes=jit-body:900,cached-blk:0,ijit:0,interp-insn:0 warp=0 when=READY\n"
                                + "[GCLK] guest_s=60.0 wall_s=63.0 cpu_s=20.0 nap_s=40.0 ratio=1.05 when=exit\n"
                                + "[GCLK] mode=work units=950 work_s=16.0 ceiling_hits=3 when=exit\n")
        self.assertEqual(obs["gclk_ready"]["cpu_s"], "16.0")
        self.assertEqual(obs["gclk"]["when"], "exit")
        self.assertEqual(obs["gclk_work_ready"]["units"], "900")
        self.assertEqual(obs["gclk_work"]["units"], "950")
        o = self.cls(obs)
        self.assertEqual(o["stimulus_receipt"]["gclk_ready.cpu_s"], "16.0")
        self.assertEqual(o["stimulus_receipt"]["gclk_work_ready.ceiling_hits"], "3")

    def test_wrapper_line_and_launch_env(self):
        w = ab.parse_wrapper_out("junk\nSLOT=7 RUNDIR=/tmp/ss-slots/slot7/runs/x EXIT=0 TIMED_OUT=1 "
                                 "LOG=/l DIAG=/d\nBOOT-VERDICT: FAIL\n")
        self.assertEqual((w["slot"], w["timed_out"], w["boot_verdict"]), (7, True, "FAIL"))
        env = ab.parse_launch_env("x=1\nenv=A=1 NS_M18_ASSET=/a/2001-12-19 - Mac OS ROM 9.0.1.rom.src/"
                                  "MacOS.elf NS_WINDOW_TITLE=slot 7 · lbl B=2\n")
        self.assertEqual(env["NS_M18_ASSET"], "/a/2001-12-19 - Mac OS ROM 9.0.1.rom.src/MacOS.elf")
        self.assertEqual((env["A"], env["B"], env["NS_WINDOW_TITLE"]), ("1", "2", "slot 7 · lbl"))


class GuestCap(unittest.TestCase):
    """#2003.  The lines below are SYNTHETIC: built from the exact printf formats in
    main_unix.cpp (gcap_fire, ns_guest_cap_init_from_env, ns_guest_cap_report) and ns_detlog.cpp,
    because no retained boot carries them yet.  They pin the parser to the format, not to a run."""
    W_OK = {"exit": 0, "timed_out": False}
    ARMED_T = ("[GUEST-CAP] ARMED kind=ticks cap=3000 (Ticks at 0x16a, read by the tick thread "
               "each wake; may overshoot by a tick or two; only as load-independent as the clock "
               "driving Ticks)\n")
    ARMED_W = ("[GUEST-CAP] ARMED kind=work cap=500000000 (checked on the CPU thread at each "
               "NS_VIRT_TICK deadline poll, units_per_tick=100000: stops at the first poll with "
               "work >= cap)\n")
    REACHED_T = ("[GUEST-CAP] REACHED kind=ticks cap=3000 ticks16a=3001 work=- thread=tick; "
                 "requesting clean stop (this ends the run at a GUEST point; it is not a score)\n")
    REACHED_W = ("[GUEST-CAP] REACHED kind=work cap=500000000 ticks16a=2210 work=500000000 "
                 "thread=cpu; requesting clean stop (this ends the run at a GUEST point; it is "
                 "not a score)\n")
    SYSV = "[SYSV] osVersion=0x0921 (9.2.1)\n"

    def cls(self, text, **kw):
        base = dict(wrapper=self.W_OK, harness_errors=[], stim=None, cond=None, af0_dump=None,
                    harness_stopped=False)
        base.update(kw)
        return ab.classify_arm(ab.parse_boot_log(text), **base)

    def test_parse_guest_cap(self):
        self.assertEqual(ab.parse_guest_cap("ticks:3000"), ("ticks", 3000))
        self.assertEqual(ab.parse_guest_cap("work:500000000"), ("work", 500000000))
        for bad in ("3000", "ticks:0", "ticks:", "tick:5", "records:5", "work:1e6", "work:-1",
                    "ticks:5s", "TICKS:5"):
            with self.assertRaises(ValueError, msg=bad):
                ab.parse_guest_cap(bad)

    def test_ticks_cap_before_ready_is_scored_not_censored(self):
        # The point of #2003: an arm that has not reached [READY] by the guest point is a guest
        # outcome at that point, not a timeout.
        o = self.cls(self.ARMED_T + self.SYSV + self.REACHED_T, guest_cap=("ticks", 3000))
        self.assertEqual((o["status"], o["censored"], o["milestone"]), ("SCORED", False, "SYSV"))
        self.assertEqual(o["ended_by"], "guest-cap:ticks")
        self.assertEqual(o["exit_reason"], "guest-cap:ticks@3001")
        self.assertEqual(o["guest_cap_reached"]["thread"], "tick")

    def test_cap_stop_is_never_a_wall_timeout(self):
        # The wrapper's watchdog can race the cap's clean unwind; the in-band REACHED wins.
        o = self.cls(self.ARMED_W + self.SYSV + self.REACHED_W, guest_cap=("work", 500000000),
                     wrapper={"exit": 0, "timed_out": True})
        self.assertEqual((o["status"], o["ended_by"]), ("SCORED", "guest-cap:work"))
        self.assertEqual(o["exit_reason"], "guest-cap:work@500000000")

    def test_wall_backstop_is_still_censored(self):
        text = self.ARMED_T + self.SYSV + ("[GUEST-CAP] REPORT kind=ticks cap=3000 reached=0 "
                                           "last_ticks16a=1200 work=-\n")
        w = {"exit": 0, "timed_out": True}
        o = self.cls(text, guest_cap=("ticks", 3000), wrapper=w)
        self.assertEqual((o["status"], o["ended_by"]), ("FATAL-HARNESS", "wall-timeout"))
        self.assertIn("TIMEOUT-CENSORED", " ".join(o["errors"]))
        self.assertEqual(o["guest_cap_report"]["last_ticks16a"], "1200")
        o = self.cls(text, guest_cap=("ticks", 3000), wrapper=w, timeout_policy="censored")
        self.assertEqual((o["status"], o["censored"]), ("CENSORED", True))

    def test_requested_but_not_armed_is_fatal_harness(self):
        o = self.cls(self.SYSV, guest_cap=("ticks", 3000))
        self.assertEqual(o["status"], "FATAL-HARNESS")
        self.assertIn("no [GUEST-CAP] ARMED line", " ".join(o["errors"]))
        o = self.cls(self.ARMED_W + self.SYSV, guest_cap=("ticks", 3000))
        self.assertEqual(o["status"], "FATAL-HARNESS")
        self.assertIn("is not the requested ticks:3000", " ".join(o["errors"]))

    def test_emulator_refusal_is_config_fatal(self):
        o = self.cls("[GUEST-CAP] FATAL NS_GUEST_CAP=work:5 needs the #1950 work counter, which "
                     "counts only under NS_VIRT_TICK=icount (#1978); it is not counting\n",
                     guest_cap=("work", 5))
        self.assertEqual(o["status"], "FATAL-HARNESS")
        self.assertIn("config refused", " ".join(o["errors"]))

    def test_ready_before_cap_keeps_ready_stop(self):
        o = self.cls(self.ARMED_T + (FIX / "vmoff-ready-c2.log").read_text(errors="replace"),
                     guest_cap=("ticks", 30000), harness_stopped=True)
        self.assertEqual((o["milestone"], o["ended_by"]), ("READY", "ready-stop"))

    def test_detlog_work_budget_kind(self):
        obs = ab.parse_boot_log("[DETLOG] BUDGET reached kind=work at cpu_record=52 work=1003 "
                                "(budget=0 budget_work=1000) ord legacy-jit=0 cached-interp=0 "
                                "ijit=0 interp-insn=0; requesting clean stop\n")
        self.assertEqual(obs["detlog_budget_kind"], "work")
        o = ab.classify_arm(obs, wrapper=self.W_OK, harness_errors=[], stim=None, cond=None,
                            af0_dump=None, harness_stopped=False)
        self.assertEqual(o["ended_by"], "detlog-budget:work")

    def test_work_cap_needs_virt_tick_before_any_boot(self):
        with tempfile.TemporaryDirectory() as td:
            base = ["run", "--profile", "heavy-finder-v0227", "--condition", "quiet",
                    "--condition", "cpu:2", "--evidence", td, "--dry-run"]
            code = ab.main(base + ["--guest-cap", "work:1000"])
            self.assertEqual(code, 2)
            code = ab.main(base + ["--guest-cap", "work:1000", "--env", "NS_VIRT_TICK=icount"])
            self.assertEqual(code, 0)
            code = ab.main(base + ["--guest-cap", "ticks:1000", "--env", "NS_GUEST_CAP=ticks:5"])
            self.assertEqual(code, 2)
            # #2036: the deterministic preset supplies NS_VIRT_TICK=icount in the emulator.
            code = ab.main(base + ["--guest-cap", "work:1000", "--time-mode", "deterministic"])
            self.assertEqual(code, 0)
            code = ab.main(base + ["--guest-cap", "work:1000", "--time-mode", "deterministic",
                                   "--env", "NS_VIRT_TICK=off"])
            self.assertEqual(code, 2)
            code = ab.main(base + ["--guest-cap", "work:1000", "--time-mode", "clamp"])
            self.assertEqual(code, 2)

    def test_effective_virt_tick_mirrors_preset_fill(self):
        self.assertEqual(ab.effective_virt_tick({}), "")
        self.assertEqual(ab.effective_virt_tick({"NS_TIME_MODE": "deterministic"}), "icount")
        self.assertEqual(ab.effective_virt_tick({"NS_TIME_MODE": "deterministic",
                                                 "NS_VIRT_TICK": ""}), "icount")
        self.assertEqual(ab.effective_virt_tick({"NS_TIME_MODE": "deterministic",
                                                 "NS_VIRT_TICK": "off"}), "off")
        self.assertEqual(ab.effective_virt_tick({"NS_TIME_MODE": "host"}), "")


def arm(key_ms="READY", ticks=7000, af0="ffff", status="SCORED", censored=False, label="x",
        fault=None, dserr=None):
    return {"status": status, "censored": censored, "milestone": key_ms, "ticks_at_ready": ticks,
            "af0_final": af0, "label": label,
            "outcome_key": f"{key_ms}|fault={fault or '-'}|dserr={dserr or '-'}"}


class Verdicts(unittest.TestCase):
    def test_outcome_only_scores_guest_keys_but_not_timing_band(self):
        conds = [ab.parse_condition("Q=quiet,clean=0"), ab.parse_condition("L=cpu:1")]
        results = [{"arm": {"label": f"{name}1"}, "condition": name,
                    "outcome": arm(ticks=ticks, af0="ffff")}
                   for name, ticks in (("Q", 1000), ("L", 3000))]
        pairs, cells = ab.score_matrix(conds, results, "outcome-only")
        self.assertEqual(pairs[0]["verdict"], "SAME-OUTCOME")
        self.assertIsNone(cells["band"])
        self.assertEqual(cells["cells"]["L"]["verdict"], "UNMEASURED")
        report = ab.render_report({"recipe_arm": "fixture", "profile": "fixture",
                                   "host_hygiene_mode": "outcome-only"}, [], pairs, cells)
        self.assertIn("Acceptance cells: UNMEASURED", report)
        self.assertIn("measurement lease=none", report)

    def test_blocked_order_cannot_print_a_timing_verdict(self):
        # #2081 item 3: same scored matrix, only the arm order differs.
        conds = [ab.parse_condition("Q=quiet"), ab.parse_condition("L=cpu:1")]
        results = [{"arm": {"label": f"{name}{i}"}, "condition": name,
                    "outcome": arm(ticks=7000 + i, af0="ffff", label=f"{name}{i}")}
                   for name in ("Q", "L") for i in (1, 2)]
        _, inter = ab.score_matrix(conds, results, "clean-cell-protected", "interleaved")
        self.assertIsNotNone(inter["band"])
        self.assertNotEqual(inter["cells"]["L"]["verdict"], "UNMEASURED")
        _, blocked = ab.score_matrix(conds, results, "clean-cell-protected", "blocked")
        for name in ("Q", "L"):
            self.assertEqual(blocked["cells"][name]["verdict"], "UNMEASURED")
            self.assertTrue(any("not interleaved" in r for r in blocked["cells"][name]["reasons"]))
        _, abba = ab.score_matrix(conds, results, "clean-cell-protected", "abba")
        self.assertEqual(abba["cells"]["L"]["verdict"], inter["cells"]["L"]["verdict"])

    def test_blocked_order_keeps_harness_failures_as_they_were(self):
        conds = [ab.parse_condition("Q=quiet"), ab.parse_condition("L=cpu:1")]
        results = [{"arm": {"label": "Q1"}, "condition": "Q", "outcome": arm(label="Q1")},
                   {"arm": {"label": "L1"}, "condition": "L",
                    "outcome": arm(status="FATAL-HARNESS", label="L1")}]
        _, cells = ab.score_matrix(conds, results, "clean-cell-protected", "blocked")
        self.assertEqual(cells["cells"]["L"]["verdict"], "FATAL-HARNESS")

    def test_same_different_fatal_censored(self):
        q = [arm(), arm()]
        self.assertEqual(ab.compare_pair("Q", q, "S", [arm(), arm()])["verdict"], "SAME-OUTCOME")
        d = ab.compare_pair("Q", q, "S", [arm(), arm("NONE", None, dserr="0071")])
        self.assertEqual(d["verdict"], "DIFFERENT-OUTCOME")
        self.assertTrue(any("NOT-ATTRIBUTABLE" in n for n in d["notes"]))
        self.assertTrue(any("n<3" in n for n in d["notes"]))
        self.assertEqual(ab.compare_pair("Q", q, "S", [arm(status="FATAL-HARNESS")])["verdict"],
                         "FATAL-HARNESS")
        c = ab.compare_pair("Q", q, "S", [arm("SYSV", None, status="CENSORED", censored=True)])
        self.assertEqual(c["verdict"], "CENSORED")
        clean = ab.compare_pair("Q", q, "S", [arm("NONE", None, dserr="0071")] * 2)
        self.assertEqual(clean["verdict"], "DIFFERENT-OUTCOME")
        self.assertFalse(any("NOT-ATTRIBUTABLE" in n for n in clean["notes"]))

    def test_band_and_cells(self):
        conds = [ab.parse_condition("quiet"), ab.parse_condition("sigstop:50/50"),
                 ab.parse_condition("cpu:1")]
        by = {"Q": [arm(ticks=7000), arm(ticks=7100)],
              "S": [arm(ticks=7600), arm(ticks=6500)],
              "L": [arm(ticks=7050), arm(ticks=9000)]}
        b = ab.band_of([7000, 7100])
        self.assertEqual((b["median"], b["spread"]), (7050.0, 100))
        self.assertAlmostEqual(b["lo"], 6345.0)        # 10% floor dominates a 100-tick spread
        cells = ab.cell_verdicts(conds, by)
        self.assertEqual(cells["cells"]["Q"]["verdict"], "PASS")
        self.assertEqual(cells["cells"]["S"]["verdict"], "PASS")
        self.assertEqual(cells["cells"]["L"]["verdict"], "FAIL")
        by["S"] = [arm(ticks=7000, af0="0071"), arm()]
        self.assertEqual(ab.cell_verdicts(conds, by)["cells"]["S"]["verdict"], "FAIL")
        by["S"] = [arm(ticks=7000, af0="0000"), arm()]   # healthy VM-off exit value
        self.assertEqual(ab.cell_verdicts(conds, by)["cells"]["S"]["verdict"], "PASS")
        by["S"] = [arm(af0=None), arm()]
        self.assertEqual(ab.cell_verdicts(conds, by)["cells"]["S"]["verdict"], "UNMEASURED")
        by["S"] = [arm(status="FATAL-HARNESS"), arm()]
        self.assertEqual(ab.cell_verdicts(conds, by)["cells"]["S"]["verdict"], "FATAL-HARNESS")
        by["Q"] = [arm("SYSV", None), arm()]
        self.assertIsNone(ab.cell_verdicts(conds, by)["band"])

    def test_rescore_retained_matrix(self):
        conds = [ab.parse_condition("quiet"), ab.parse_condition("sigstop:50/50")]
        def res(c, i, ticks):
            o = dict(arm(ticks=ticks, af0="0000", label=f"{c}{i}"), errors=[], fault=None,
                     af0_source="exit-ramdump", af0_transitions=[], exit_reason="x")
            return {"arm": {"label": f"{c}{i}"}, "condition": c, "outcome": o}
        data = {"meta": {"recipe_arm": "t", "profile": "p"},
                "conditions": [ab.asdict(c) for c in conds],
                "arms": [res("Q", 1, 1000), res("S", 1, 1050), res("Q", 2, 1010), res("S", 2, 990)]}
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "matrix.json").write_text(json.dumps(data))
            args = types.SimpleNamespace(evidence=d)
            from contextlib import redirect_stdout
            import io
            with redirect_stdout(io.StringIO()):
                self.assertEqual(ab.cmd_rescore(args), 0)
            text = (Path(d) / "REPORT.rescored.txt").read_text()
        self.assertIn("SAME-OUTCOME", text)
        self.assertRegex(text, r"S\s+PASS")

    def test_wide_spread_band(self):
        b = ab.band_of([6000, 8000])
        self.assertEqual((b["lo"], b["hi"]), (5000.0, 9000.0))


class BootLockTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name) / "ns-boot-lock"

    def tearDown(self):
        self.tmp.cleanup()

    def lock(self, **kw):
        kw.setdefault("log", lambda *_: None)
        return ab.BootLock(self.root, **kw)

    def test_owner_file_and_release(self):
        lk = self.lock()
        exp = ab.dt.datetime.now().astimezone()
        lk.acquire("purpose x", exp, "/r", 1)
        kv = ab.read_kv(self.root / "owner")
        self.assertEqual(kv["pid"], str(os.getpid()))
        for key in ("started", "purpose", "expires"):
            self.assertTrue(kv.get(key))
        lk.release()
        self.assertFalse(self.root.exists())

    def test_live_lock_is_never_stolen(self):
        self.root.mkdir()
        other = spawn_target()
        try:
            (self.root / "owner").write_text(f"pid={other.pid}\nstarted=x\npurpose=y\n")
            with self.assertRaises(ab.Harness):
                self.lock(poll_s=0.05).acquire("p", ab.dt.datetime.now(), "/r", 0.3)
            self.assertEqual(ab.read_kv(self.root / "owner")["pid"], str(other.pid))
        finally:
            other.kill()
            other.wait(timeout=30)

    def test_dead_lock_reclaimed_with_record(self):
        dead = subprocess.Popen([sys.executable, "-c", "pass"])
        dead.wait(timeout=30)
        self.root.mkdir()
        (self.root / "owner").write_text(f"pid={dead.pid}\nstarted=then\npurpose=gone\n")
        lk = self.lock(grace_s=0.1)
        lk.acquire("p", ab.dt.datetime.now().astimezone(), "/r", 5)
        kv = ab.read_kv(self.root / "owner")
        self.assertEqual((kv["pid"], kv["reclaimed_from_pid"]), (str(os.getpid()), str(dead.pid)))
        self.assertIn("reclaimed DEAD", Path(str(self.root) + ".reclaims").read_text())
        lk.release()

    def test_release_leaves_a_lock_that_is_not_ours(self):
        lk = self.lock()
        lk.acquire("p", ab.dt.datetime.now().astimezone(), "/r", 1)
        (self.root / "owner").write_text("pid=1\nstarted=x\npurpose=someone else\n")
        lk.release()
        self.assertTrue(self.root.exists())


    def test_measurement_marker_only_when_asked(self):
        lk = self.lock(measurement=True)
        lk.acquire("p", ab.dt.datetime.now().astimezone(), "/r", 1)
        self.assertEqual(ab.read_kv(self.root / "owner").get("measurement"), "1")
        lk.release()
        lk = self.lock()
        lk.acquire("p", ab.dt.datetime.now().astimezone(), "/r", 1)
        self.assertNotIn("measurement", ab.read_kv(self.root / "owner"))
        lk.release()


class MatrixLeaseTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.path = Path(self.tmp.name) / "ns-measurement-lease"
        self.exp = ab.dt.datetime.now().astimezone()
        # acquire() runs a gate-hold (Ken decision 3): never on the host's real gate lock.
        self.gates = Path(self.tmp.name) / "gates"
        env = patch.dict(os.environ, {"NS_GATES_LOCK_ROOT": str(self.gates),
                                      "NS_MEASUREMENT_RECEIPTS": str(Path(self.tmp.name) / "r")})
        env.start()
        self.addCleanup(env.stop)

    def tearDown(self):
        self.tmp.cleanup()

    def test_gate_hold_starts_with_the_lease_and_ends_at_release(self):
        ml = ab.MatrixMeasurementLease(self.path, log=lambda *_: None)
        ml.acquire("matrix gate-hold", self.exp)
        marker = ab.read_kv(self.gates / "measurement")
        self.assertEqual(marker.get("state"), "held")
        self.assertEqual(marker.get("owner_pid"), str(os.getpid()))
        self.assertIsNotNone(ml.gate_holder)
        ml.release()
        deadline = ab.time.monotonic() + 10
        while (self.gates / "measurement").exists() and ab.time.monotonic() < deadline:
            ab.time.sleep(0.1)
        self.assertFalse((self.gates / "measurement").exists(), "gates still held after release")

    def test_write_and_release(self):
        ml = ab.MatrixMeasurementLease(self.path, log=lambda *_: None)
        ml.acquire("matrix x", self.exp)
        kv = ab.read_kv(self.path)
        self.assertEqual((kv["pid"], kv["measurement"]), (str(os.getpid()), "1"))
        for key in ("started", "purpose", "expires"):
            self.assertTrue(kv.get(key))
        ml.release()
        self.assertFalse(self.path.exists())

    def test_never_overwrites_a_live_holder_and_never_removes_it(self):
        other = spawn_target()
        try:
            self.path.write_text(f"pid={other.pid}\nmeasurement=1\npurpose=theirs\n")
            ml = ab.MatrixMeasurementLease(self.path, log=lambda *_: None)
            ml.acquire("mine", self.exp)
            ml.release()
            self.assertEqual(ab.read_kv(self.path)["purpose"], "theirs")
        finally:
            other.kill()
            other.wait(timeout=30)

    def test_replaces_a_dead_holder(self):
        dead = subprocess.Popen([sys.executable, "-c", "pass"])
        dead.wait(timeout=30)
        self.path.write_text(f"pid={dead.pid}\nmeasurement=1\npurpose=gone\n")
        ml = ab.MatrixMeasurementLease(self.path, log=lambda *_: None)
        ml.acquire("mine", self.exp)
        self.assertEqual(ab.read_kv(self.path)["pid"], str(os.getpid()))
        ml.release()


# Fake `ps -axo pid=,ppid=,ucomm=` / `ps -axww -o pid=,args=` tables.  Pids 100..199 are the
# harness's own tree (100 is the harness itself, 90 its parent make); 500+ are foreign.
PS_COMM = """\
    1     0 launchd
   90    80 make
  100    90 Python
  101   100 bash
  102   101 SheepShaver
  103   100 clang
  500     1 clang
  501   500 cc1plus
  502     1 ld
  503     1 ccache
  504     1 Python
  505     1 grep
  506     1 Google Chrome He
  507     1 zsh
  508     1 Python
"""
PS_ARGS = """\
    1 /sbin/launchd
   90 make -C SheepShaver test-tools-ci
  100 /usr/bin/python3 ns-load-ab run
  101 bash ss-slot-boot.sh
  102 /x/SheepShaver --config p
  103 /usr/bin/clang -c own.c
  500 /Library/Developer/CommandLineTools/usr/bin/clang -c /a b/foreign.cpp
  501 /usr/lib/gcc/cc1plus -quiet x.cpp
  502 /usr/bin/ld -o out a.o
  503 ccache g++ -c y.cpp
  504 /opt/homebrew/bin/python3 -m unittest -v test_x
  505 grep make clang
  506 /Applications/Google Chrome.app/Contents/Frameworks/Google Chrome Helper --type=gpu
  507 -zsh
  508 /usr/bin/python3 /usr/local/bin/pytest -q
"""
FAKE_PS_CLEAN = ("    1     0 launchd\n", "    1 /sbin/launchd\n")
FAKE_PS_FOREIGN_CLANG = ("    1     0 launchd\n999991     1 clang\n",
                         "    1 /sbin/launchd\n999991 /usr/bin/clang -c other-agent.cpp\n")


class CompilerCensusTests(unittest.TestCase):
    def test_parse_ps_joins_by_pid_with_spaces_in_both_columns(self):
        rows = ab.parse_ps(PS_COMM, PS_ARGS)
        self.assertEqual(rows[506]["ucomm"], "Google Chrome He")
        self.assertTrue(rows[500]["args"].endswith("/a b/foreign.cpp"))
        self.assertEqual(rows[102]["ppid"], 101)
        # A pid in only one snapshot keeps what is known; garbage lines are skipped.
        rows = ab.parse_ps(PS_COMM + "garbage line\n  777   1 cc1\n", PS_ARGS + "x y\n")
        self.assertEqual((rows[777]["ucomm"], rows[777]["args"]), ("cc1", ""))

    def test_census_name(self):
        cases = {("clang", ""): "clang", ("cc1plus", ""): "cc1plus", ("ld", ""): "ld",
                 ("ld64", ""): "ld64", ("ccache", ""): "ccache", ("make", ""): "make",
                 ("gmake", ""): "make", ("cc1", ""): "cc1",
                 ("Python", "/usr/bin/python3 -m unittest -v t"): "unittest",
                 ("Python", "/usr/bin/python3 /usr/local/bin/pytest -q"): "pytest",
                 ("Python", "python3 -m pytest"): "pytest",
                 ("grep", "grep make clang"): None, ("zsh", "-zsh"): None,
                 ("Python", "python3 ns-load-ab run"): None,
                 ("vim", "vim test_unittest.py"): None}
        for (uc, args), want in cases.items():
            with self.subTest(ucomm=uc, args=args):
                self.assertEqual(ab.census_name(uc, args), want)

    def test_own_tree_excludes_descendants_and_ancestors(self):
        rows = ab.parse_ps(PS_COMM, PS_ARGS)
        own = ab.own_tree(rows, 100)
        self.assertTrue({90, 80, 100, 101, 102, 103} <= own | {80})
        self.assertFalse(own & {500, 501, 502, 503, 504, 505})
        c = ab.classify_census(rows, 100)
        # own clang 103 and ancestor make 90 are own; 500..504 and 508 are foreign.
        self.assertEqual(c["own"], 2)
        self.assertEqual(c["foreign"], 6)
        self.assertEqual(c["by_name"], {"clang": 1, "cc1plus": 1, "ld": 1, "ccache": 1,
                                        "unittest": 1, "pytest": 1})
        self.assertEqual(ab.classify_census(ab.parse_ps(*FAKE_PS_CLEAN), 100)["foreign"], 0)

    def test_summary_voids_on_pre_or_during_not_post(self):
        clean = {"ok": True, "foreign": 0, "own": 0, "by_name": {}, "examples": []}
        dirty = {"ok": True, "foreign": 1, "own": 0, "by_name": {"clang": 1},
                 "examples": [{"pid": 5, "name": "clang", "args": "clang -c x"}]}
        def s(ph, rec, t=1.0):
            return dict(rec, phase=ph, t=t)
        post_only = ab.census_summary([s("pre", clean), s("during", clean), s("post", dirty)], 5)
        self.assertFalse(post_only["contaminated"])
        self.assertEqual(post_only["foreign_max"]["post"], 1)
        for ph in ("pre", "during"):
            with self.subTest(phase=ph):
                recs = [s("pre", clean), s("during", clean), s("post", clean)]
                recs.append(s(ph, dirty, 2.0))
                out = ab.census_summary(recs, 5)
                self.assertTrue(out["contaminated"])
                self.assertEqual(out["first_foreign"]["phase"], ph)
        unread = ab.census_summary([{"ok": False, "phase": "pre", "t": 1},
                                    {"ok": False, "phase": "during", "t": 2}], 5)
        self.assertFalse(unread["measured"])
        self.assertEqual(unread["unreadable"], {"pre": 1, "during": 1, "post": 0})

    def test_sampler_pre_during_post(self):
        calls = []
        def snap():
            calls.append(1)
            return FAKE_PS_CLEAN
        c = ab.CompilerCensus(0.2, self_pid=100, snap=snap)
        c.sample("pre")
        c.start()
        # Event-ordered: stop once the sampler thread has taken two "during"
        # samples (snap calls 2 and 3), not after a fixed 0.7 s. Under
        # `taskpolicy -b` the 0.2 s interval thread was descheduled long enough
        # to take only one sample in 0.7 s (#2063). A sampler that never samples
        # during the arm still fails, after the hang bound.
        self.assertTrue(wait_until(lambda: len(calls) >= 3), "no during-phase samples")
        c.stop()
        c.sample("post")
        rec = c.record()
        self.assertEqual((rec["samples"]["pre"], rec["samples"]["post"]), (1, 1))
        self.assertGreaterEqual(rec["samples"]["during"], 2)
        self.assertTrue(rec["measured"])
        self.assertFalse(rec["contaminated"])
        c2 = ab.CompilerCensus(0.2, self_pid=100, snap=lambda: None)
        c2.sample("pre")
        self.assertFalse(c2.record()["measured"])

    def classify(self, cond, census, **kw):
        obs = fixture("vmoff-ready-c2.log")
        return ab.classify_arm(obs, wrapper={"exit": 0, "timed_out": False}, harness_errors=[],
                               stim=None, cond=ab.parse_condition(cond), af0_dump="ffff",
                               harness_stopped=True, census=census, **kw)

    def test_classify_arm_census_rules(self):
        dirty = ab.census_summary([{"ok": True, "phase": "during", "t": 1, "foreign": 1, "own": 0,
                                    "by_name": {"clang": 1},
                                    "examples": [{"pid": 7, "name": "clang", "args": "clang -c q"}]}], 5)
        clean = ab.census_summary([{"ok": True, "phase": "pre", "t": 1, "foreign": 0, "own": 0,
                                    "by_name": {}, "examples": []}], 5)
        self.assertEqual(self.classify("Q=quiet", clean)["status"], "SCORED")
        o = self.classify("Q=quiet", dirty)
        self.assertEqual(o["status"], "VOID-CONTAMINATED")
        self.assertIn("pid 7", o["void"][0])
        o = self.classify("L=cpu:2", dirty)
        self.assertEqual(o["status"], "SCORED")          # loaded cell default: recorded only
        self.assertTrue(o["census_note"])
        self.assertEqual(self.classify("L=cpu:2,clean=1", dirty)["status"], "VOID-CONTAMINATED")
        self.assertEqual(self.classify("Q=quiet,clean=0", dirty)["status"], "SCORED")
        o = self.classify("Q=quiet", None)
        self.assertEqual(o["status"], "FATAL-HARNESS")    # a clean cell with no witness
        self.assertIn("census UNMEASURED", o["errors"][0])
        self.assertEqual(self.classify("L=cpu:2", None)["status"], "SCORED")
        # A harness failure outranks contamination.
        o = ab.classify_arm(fixture("vmoff-ready-c2.log"), wrapper=None, harness_errors=["boom"],
                            stim=None, cond=ab.parse_condition("Q=quiet"), af0_dump=None,
                            harness_stopped=False, census=dirty)
        self.assertEqual(o["status"], "FATAL-HARNESS")

    def test_condition_clean_option(self):
        self.assertTrue(ab.parse_condition("quiet").is_clean)
        self.assertFalse(ab.parse_condition("cpu:2").is_clean)
        self.assertTrue(ab.parse_condition("cpu:2,clean=1").is_clean)
        self.assertFalse(ab.parse_condition("quiet,clean=0").is_clean)
        with self.assertRaises(ValueError):
            ab.parse_condition("quiet,clean=yes")

    def test_void_arms_are_excluded_from_pairs_and_cells(self):
        def arm(label, status, ticks=100):
            return {"label": label, "status": status, "milestone": "READY", "fault": None,
                    "dserr": None, "af0_final": "ffff", "ticks_at_ready": ticks,
                    "outcome_key": "READY|fault=-|dserr=-", "censored": False,
                    "void": ["clang"] if status == "VOID-CONTAMINATED" else []}
        q = [arm("Q1", "SCORED"), arm("Q2", "VOID-CONTAMINATED", 999)]
        l = [arm("L1", "SCORED")]
        p = ab.compare_pair("Q", q, "L", l)
        self.assertEqual(p["verdict"], "SAME-OUTCOME")
        self.assertEqual(p["n"], {"Q": 1, "L": 1})
        self.assertEqual(p["n_void_contaminated"], {"Q": 1, "L": 0})
        p = ab.compare_pair("Q", [arm("Q2", "VOID-CONTAMINATED")], "L", l)
        self.assertEqual(p["verdict"], "VOID-CONTAMINATED")
        p = ab.compare_pair("Q", [arm("Q2", "VOID-CONTAMINATED"), arm("Q3", "FATAL-HARNESS")], "L", l)
        self.assertEqual(p["verdict"], "FATAL-HARNESS")
        conds = [ab.parse_condition("Q=quiet"), ab.parse_condition("L=cpu:1")]
        cells = ab.cell_verdicts(conds, {"Q": q, "L": l})
        self.assertEqual(cells["cells"]["Q"]["verdict"], "VOID-CONTAMINATED")
        self.assertEqual(cells["band"]["median"], 100)   # the void arm's 999 is not in the band
        self.assertEqual(cells["cells"]["L"]["verdict"], "PASS")


class StressorLifecycle(unittest.TestCase):
    def setUp(self):
        self.target = spawn_target()

    def tearDown(self):
        try:
            os.kill(self.target.pid, signal.SIGCONT)
        except ProcessLookupError:
            pass
        self.target.kill()
        self.target.wait(timeout=30)

    def throttler(self, stop_ms=60, run_ms=20, identity_ok=lambda: True, trigger=lambda: True,
                  cap=30.0, window=None):
        return ab.SigstopThrottler(self.target.pid, stop_ms, run_ms, identity_ok, trigger,
                                   time.monotonic() + cap, window_s=window, poll_s=0.02)

    def test_cpu_workers_are_reaped(self):
        cpu = ab.CpuStressor(2, 60)
        cpu.start()
        pids = cpu.pids
        self.assertTrue(all(ab._pid_alive(p) for p in pids))
        cpu.stop()
        rec = cpu.record()
        self.assertEqual(rec["alive_after_stop"], [])
        self.assertFalse(any(ab._pid_alive(p) for p in pids))

    def test_cpu_worker_self_exits_at_deadline(self):
        cpu = ab.CpuStressor(1, 0.5)
        cpu.start()
        self.assertTrue(wait_until(lambda: cpu.procs[0].poll() is not None))
        cpu.stop()

    def test_duty_cycle_stops_and_always_resumes(self):
        t = self.throttler(stop_ms=200, run_ms=20)
        t.start()
        self.assertTrue(wait_until(lambda: is_stopped(self.target.pid)), "never stopped")
        t.stop()  # called while (likely) stopped: must resume at once
        self.assertFalse(is_stopped(self.target.pid))
        rec = t.record()
        self.assertTrue(rec["triggered"])
        self.assertGreaterEqual(rec["cycles"], 1)
        self.assertEqual(rec["end_reason"], "halted")

    def test_window_ends_throttling_and_resumes(self):
        t = self.throttler(stop_ms=30, run_ms=10, window=0.4)
        t.start()
        t.thread.join(timeout=HANG_S)
        self.assertFalse(t.thread.is_alive())
        self.assertFalse(is_stopped(self.target.pid))
        self.assertGreater(t.record()["stopped_fraction"], 0.3)
        t.stop()

    def test_error_inside_loop_still_resumes(self):
        calls = {"n": 0}

        def flaky():
            calls["n"] += 1
            if calls["n"] >= 3:
                raise RuntimeError("identity check blew up")
            return True
        t = self.throttler(stop_ms=40, run_ms=10, identity_ok=flaky)
        t.start()
        t.thread.join(timeout=HANG_S)
        self.assertEqual(t.record()["end_reason"], "error")
        self.assertFalse(is_stopped(self.target.pid))
        t.stop()

    def test_identity_loss_ends_throttling(self):
        t = self.throttler(identity_ok=lambda: False)
        t.start()
        t.thread.join(timeout=HANG_S)
        self.assertEqual((t.record()["end_reason"], t.cycles), ("identity-lost", 0))
        self.assertFalse(is_stopped(self.target.pid))
        t.stop()

    def test_trigger_never_seen_applies_nothing(self):
        t = self.throttler(trigger=lambda: False, cap=0.3)
        t.start()
        t.thread.join(timeout=HANG_S)
        self.assertEqual(t.record()["end_reason"], "trigger-never-seen")
        self.assertFalse(t.record()["triggered"])
        t.stop()

    def test_cont_all_is_the_signal_and_atexit_path(self):
        t = self.throttler(stop_ms=2000, run_ms=10)
        t.start()
        self.assertTrue(wait_until(lambda: is_stopped(self.target.pid)))
        ab.SigstopThrottler.cont_all()
        self.assertTrue(wait_until(lambda: not is_stopped(self.target.pid)))
        t.stop()

    def test_guardian_resumes_when_the_harness_is_sigkilled(self):
        """The severe case: the harness dies holding the target stopped, and runs no handler."""
        child_src = textwrap.dedent(f"""
            import importlib.machinery, importlib.util, os, signal, sys, time
            L = importlib.machinery.SourceFileLoader("m", {str(HERE / 'ns-load-ab')!r})
            s = importlib.util.spec_from_loader("m", L); m = importlib.util.module_from_spec(s)
            sys.modules["m"] = m
            L.exec_module(m)
            g = m.SigcontGuardian({self.target.pid}, "-", "0")
            os.kill({self.target.pid}, signal.SIGSTOP)
            print("ready", flush=True)
            time.sleep(60)
        """)
        child = subprocess.Popen([sys.executable, "-c", child_src], stdout=subprocess.PIPE, text=True)
        try:
            self.assertEqual(_read_line_bounded(child.stdout, HANG_S).strip(), "ready")
            # Wait for the stop to be visible rather than assume it already is:
            # `ps` shows a stop only once the target has handled the signal.
            self.assertTrue(wait_until(lambda: is_stopped(self.target.pid)), "target never stopped")
            child.kill()          # SIGKILL: no finally, no atexit, no handler runs
            child.wait(timeout=30)
            self.assertTrue(wait_until(lambda: not is_stopped(self.target.pid)),
                            "guardian did not SIGCONT after the harness was SIGKILLed")
        finally:
            if child.poll() is None:
                child.kill()
                child.wait(timeout=30)
            child.stdout.close()

    def test_guardian_refuses_a_pid_the_lease_no_longer_names(self):
        with tempfile.TemporaryDirectory() as d:
            lease = Path(d) / "lease"
            lease.write_text(f"emu_pid=999999\nstart=5\n")
            g = ab.SigcontGuardian(self.target.pid, str(lease), "5")
            os.kill(self.target.pid, signal.SIGSTOP)
            # Establish the precondition before the negative check: a stop not
            # yet visible would read exactly like a guardian's SIGCONT.
            self.assertTrue(wait_until(lambda: is_stopped(self.target.pid)), "target never stopped")
            g.disarm()
            # Event-ordered negative: the guardian's only chance to signal is
            # before it exits, so wait for its exit rather than a fixed 0.3 s.
            # disarm()'s own 10 s wait is production behaviour and gives up
            # silently; under load the guardian can still be starting then,
            # and a later lease rewrite below would reach it (#2063).
            self.assertIsNotNone(wait_exit(g.proc), "guardian never exited after disarm")
            self.assertTrue(is_stopped(self.target.pid), "guardian signalled a pid the lease does not name")
            lease.write_text(f"emu_pid={self.target.pid}\nstart=5\n")
            g2 = ab.SigcontGuardian(self.target.pid, str(lease), "5")
            g2.disarm()
            self.assertIsNotNone(wait_exit(g2.proc), "guardian never exited after disarm")
            # The guardian SIGCONTs before it exits, so no further wait is needed.
            self.assertFalse(is_stopped(self.target.pid), "guardian did not resume a pid the lease names")


FAKE_EMU = r"""
import os, signal, sys, time
from pathlib import Path
log = open(sys.argv[1], "a", buffering=1)
def term(*_):
    dump = os.environ.get("NS_EXIT_RAMDUMP")
    if dump and "FAKE_DUMP_WORD" in os.environ:
        Path(dump).write_bytes(bytes(0xaf0) + bytes.fromhex(os.environ["FAKE_DUMP_WORD"]))
    log.write("[TERM-DUMP] SIGTERM received - draining atexit dumps from safe context\n")
    log.write("[DUMP-DONE] atexit dumps complete\n")
    sys.exit(0)
signal.signal(signal.SIGTERM, term)
ready = sys.argv[2] == "1"
log.write("[RTC-EPOCH] ARMED NS_RTC_EPOCH=3061152000 (fake)\n")
time.sleep(0.8)
if "FAKE_INSTALLER_BACKEND" in os.environ:
    log.write("[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=off xlate=requested -- fixture\n")
    log.write("[VM-STATE] policy=hybrid source=NS_M18_GUEST_VM_OFF=1 default_here=guest-controlled (#1897, #3451)\n")
    log.write(f"[ATA] backend: {os.environ['FAKE_INSTALLER_BACKEND']} (1 sectors, read-write)\n")
    log.write("[SYSV] osVersion=0x0922 (9.2.2)\n")
else:
    log.write("[SYSV] osVersion=0x0921 (9.2.1)\n")
if ready:
    time.sleep(0.8)
    log.write("[BOOT] idle frontApp='Finder' modal=0 win=0x1 title='Desktop' menubar=20 ticks=100 (1.6s)\n")
    log.write("[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=120 (2.0s)\n")
while True:
    time.sleep(0.05)
"""

# A stand-in for `sheep boot`: parses the same argv, writes the slot lease the way the wrapper
# does (label/start/rundir, then emu_pid after launch), runs the fake emulator with a SIGTERM
# timeout, appends exit_status/end and prints the wrapper's result line.
FAKE_SHEEP = r"""
import os, signal, subprocess, sys, tempfile, time
from pathlib import Path
a = sys.argv[1:]
if a[:2] == ["resolve", "iso-922"]:
    candidate = Path(os.environ["NS_SHEEP_ISO_922"])
    if "--deep" in a and candidate.read_bytes() != b"valid fixture":
        print("asset hash mismatch", file=sys.stderr)
        sys.exit(1)
    print(candidate)
    sys.exit(0)
if "FAKE_PREP_RECEIPT" in os.environ:
    partial = Path(tempfile.mkdtemp(prefix="sheep-media-")) / "partial.dsk"
    partial.write_bytes(b"partial")
    Path(os.environ["FAKE_PREP_RECEIPT"]).write_text(str(partial))
    os.kill(os.getpid(), signal.SIGTERM)
label = a[a.index("--label") + 1]; timeout = int(a[a.index("--timeout") + 1])
slot = a[a.index("--slot") + 1]
env = [a[i + 1] for i, x in enumerate(a) if x == "--env"]
root = Path(os.environ["NS_SLOTS_ROOT"]); sd = root / f"slot{slot}"
(sd / "lock").mkdir(parents=True)
start = int(time.time())
rd = sd / "runs" / f"{start}.{os.getpid()}"; rd.mkdir(parents=True)
launch = "profile=" + a[a.index("--profile") + 1] + "\n"
prefs = "nosound true\nautorepair false\n"
if "--media" in a:
    source = a[a.index("--media") + 1]
    backend = str(rd / "wrapped image.dsk")
    os.environ["FAKE_INSTALLER_BACKEND"] = backend
    cdrom = os.environ["NS_SHEEP_ISO_922"]
    prefs += f"cdrom {cdrom}\n"
    if Path(source).is_file():
        print(f"ATA source bytes: {Path(source).read_bytes()!r}", flush=True)
        print(f"CD source bytes: {Path(cdrom).read_bytes()!r}", flush=True)
    env += [f"NS_M18_ATA_IMAGE={backend}", f"NS_M18_DISK_ISO={backend}"]
    launch += f"ata_identity=media:path={source}:size=2048:mtime_ns=1\n"
(rd / "launch").write_text(launch + "env=NS_TERM_DUMP=1 " + " ".join(env) + f" HOME={rd}\n")
(rd / "prefs").write_text(prefs)
for item in env:
    if item.startswith("NS_EXIT_RAMDUMP="):
        os.environ["NS_EXIT_RAMDUMP"] = item.partition("=")[2]
lease = sd / "lease"
base = f"slot={slot}\nlabel={label}\nwrapper_pid={os.getpid()}\nstart={start}\nrundir={rd}\n"
lease.write_text(base)
emu = subprocess.Popen([sys.executable, os.environ["FAKE_EMU"], str(rd / "boot.log"),
                        os.environ.get("FAKE_READY", "1")])
lease.write_text(base + f"emu_pid={emu.pid}\n")
timed_out = 0
try:
    code = emu.wait(timeout=timeout)
except subprocess.TimeoutExpired:
    timed_out = 1
    emu.terminate(); code = emu.wait()
lease.write_text(base + f"emu_pid={emu.pid}\nexit_status={code}\nend={int(time.time())}\n")
os.rmdir(sd / "lock")
print(f"SLOT={slot} RUNDIR={rd} EXIT={code} TIMED_OUT={timed_out} LOG={rd}/boot.log DIAG=x")
"""

FAKE_LOADGATE = r"""#!/bin/sh
case "$1" in
  monitor) exec sleep 600 ;;
  report) echo "[LOADGATE] verdict=QUIET phase=during metric=load5 threshold=4 samples=1 min=1.00 mean=1.00 max=1.00 last=1.00 accept_high=0" ;;
  *) echo "[LOADGATE-SAMPLE] fake" ;;
esac
"""


class RunnerIntegration(unittest.TestCase):
    """The whole arm path against a fake wrapper and emulator: lock, lease binding, stimulus,
    stop-after-[READY] by lease emu_pid, collection, and cleanup on the error path."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        t = Path(self.tmp.name)
        self.slots = t / "slots"
        (t / "emu.py").write_text(FAKE_EMU)
        (t / "sheep.py").write_text(FAKE_SHEEP)
        (t / "loadgate.sh").write_text(FAKE_LOADGATE)
        sheep = t / "sheep"
        sheep.write_text(f"#!/bin/sh\nexec {sys.executable} {t / 'sheep.py'} \"$@\"\n")
        sheep.chmod(0o755)
        self.old_env = dict(os.environ)
        os.environ.update({"NS_SLOTS_ROOT": str(self.slots), "FAKE_EMU": str(t / "emu.py")})
        self.args = types.SimpleNamespace(
            profile="fake", sheep=sheep, loadgate=t / "loadgate.sh", slots_root=self.slots,
            # lock_wait/launch_wait are hang bounds on the private lock and the
            # fake wrapper's lease: both return on the event, and a 10 s launch
            # budget was overrun by a loaded `taskpolicy -b` run (#2063).
            lock_root=t / "ns-boot-lock", lock_wait=HANG_S, launch_wait=HANG_S, load_interval=1,
            binary=Path(sys.executable), no_binary_check=True, no_exit_ramdump=True,
            keep_ramdump=False, stop_after_ready=0.6, timeout_policy="fatal-harness",
            prefs_file=t / "pinned.prefs", census_interval=0.2,
            # The real host may be compiling (another agent's gate): feed a clean process
            # table so these arms test the path, not this machine's workload.
            census_ps=lambda: FAKE_PS_CLEAN)
        self.evidence = t / "evidence"

    def tearDown(self):
        os.environ.clear()
        os.environ.update(self.old_env)
        self.tmp.cleanup()

    def run_one(self, spec, timeout=int(HANG_S), env=None):
        cond = ab.parse_condition(spec)
        base = ab.parse_condition("Q=quiet")
        conds = [base, cond] if cond.name != "Q" else [cond, ab.parse_condition("X=cpu:1")]
        arms = [a for a in ab.build_plan(conds, 1, "it", timeout, env or {"NS_RTC_EPOCH": "3061152000"})
                if a.cond == cond.name]
        r = ab.Runner(self.args, conds, arms, self.evidence, checker=lease_checker, log=lambda *_: None)
        return r, r.run_arm(arms[0])

    def test_sigstop_arm_end_to_end(self):
        r, res = self.run_one("S=sigstop:40/20")
        o = res["outcome"]
        self.assertEqual(o["status"], "SCORED", o["errors"])
        self.assertEqual((o["milestone"], o["ticks_at_ready"]), ("READY", 120))
        self.assertEqual(o["exit_reason"], "harness-stop-after-ready")
        st = res["stimulus"]
        self.assertGreater(st["cycles"], 0)
        self.assertFalse(ab._pid_alive(res["identity"]["emu_pid"]))
        self.assertFalse(self.args.lock_root.exists(), "boot lock not released")
        self.assertTrue((self.evidence / "it-S1" / "boot.log").exists())
        self.assertTrue((self.evidence / "it-S1" / "lease").exists())

    def test_cpu_arm_reaps_workers(self):
        r, res = self.run_one("L=cpu:2,lead=0.2")
        st = res["stimulus"]
        self.assertEqual(st["alive_after_stop"], [])
        self.assertFalse(any(ab._pid_alive(p) for p in st["pids"]))
        self.assertEqual(res["outcome"]["status"], "SCORED", res["outcome"]["errors"])

    def test_env_not_landing_is_caught(self):
        # The fake launch record drops nothing, so inject a mismatch through the env value.
        r, res = self.run_one("Q=quiet", env={"NS_RTC_EPOCH": "3061152000", "NS_X": "1"})
        self.assertEqual(res["outcome"]["status"], "SCORED", res["outcome"]["errors"])
        launch = (self.evidence / "it-Q1" / "launch").read_text()
        self.assertIn("NS_X=1", launch)

    def test_installer_arm_uses_explicit_media_and_scores_its_witnesses(self):
        self.args.profile = "newworld-e2e-v0228"
        self.args.recipe_media = Path(self.tmp.name) / "universal 922.iso"
        _, res = self.run_one("Q=quiet", env={"NS_RTC_EPOCH": "3061152000",
                                            ab.VM_PIN_NAME: ab.VM_PIN_VALUE})
        self.assertEqual(res["outcome"]["status"], "SCORED", res["outcome"])
        self.assertEqual(res["outcome"]["sysv"], "0x0922")
        rd = Path(res["evidence"])
        command = (rd / "command.txt").read_text()
        self.assertIn(f"--media '{self.args.recipe_media}'", command)

        # A wrapper PASS or Finder READY is insufficient for a wrong or unmeasured arm.
        log = (rd / "boot.log").read_text()
        launch = ab.read_kv(rd / "launch")
        launch_env = ab.parse_launch_env((rd / "launch").read_text())
        prefs = (rd / "prefs").read_text()
        for wrong_log, wrong_launch, error in (
            (log.replace("0x0922", "0x0921"), launch, "expected [SYSV]"),
            (log.replace("rom=v02.28", "rom=v02.27"), launch, "expected finalized [ARCHITECTURE]"),
            (log.replace("architecture=coherent", "SELECTING architecture=coherent"), launch,
             "expected finalized [ARCHITECTURE]"),
            (log.replace("vm=off", "vm=on"), launch, "expected finalized [ARCHITECTURE]"),
            (log.replace("source=NS_M18_GUEST_VM_OFF=1", "source=default"), launch,
             "expected [VM-STATE]"),
            (log + "[VM-STATE] state=forced-zero source=fixture (#1897)\n", launch,
             "guest VM receipts contradict"),
            (log + "[XLATE] VM-SHADOW DECLINED\n", launch, "guest VM receipts contradict"),
            (log.replace("[ATA] backend:", "[ATA] WARNING:"), launch, "ATA source or backend"),
            (log, dict(launch, profile="heavy-finder-v0227"), "installer profile"),
            (log, dict(launch, ata_identity="managed:path=/old.dsk:size=2048"), "ATA source"),
            (log, {}, "installer profile"),
        ):
            with self.subTest(error=error, log=wrong_log, launch=wrong_launch):
                obs = ab.parse_boot_log(wrong_log)
                errors = ab.installer_arm_errors(wrong_log, obs, wrong_launch, launch_env, prefs,
                                                 self.args.profile, self.args.recipe_media)
                result = ab.classify_arm(obs, wrapper={"exit": 0, "boot_verdict": "PASS"},
                                         harness_errors=errors, stim=None, cond=None,
                                         af0_dump=None, harness_stopped=True)
                self.assertEqual(result["status"], "FATAL-HARNESS")
                self.assertIn(error, " ".join(result["errors"]))
        errors = ab.installer_arm_errors(log, ab.parse_boot_log(log), launch, launch_env,
                                         "cdrom /other.iso\n", self.args.profile,
                                         self.args.recipe_media)
        self.assertIn("installer CD prefs do not name the verified ISO snapshot", errors)

    def test_installer_snapshot_feeds_both_media_paths_after_original_changes(self):
        source = Path(self.tmp.name) / "original.iso"
        source.write_bytes(b"valid fixture")
        previous = source.stat()
        os.environ[ab.INSTALLER_ASSET_ENV] = str(source)
        self.args.profile = "newworld-e2e-v0228"
        env = {"NS_RTC_EPOCH": "3061152000", ab.VM_PIN_NAME: ab.VM_PIN_VALUE}
        with tempfile.TemporaryDirectory() as scratch:
            original, self.args.recipe_media = ab.snapshot_installer(
                self.args.sheep, "iso-922", Path(scratch).resolve())
            self.assertEqual(original, source.resolve())
            _, first = self.run_one("Q=quiet", env=env)
            source.write_bytes(b"wrong fixture")
            os.utime(source, ns=(previous.st_atime_ns, previous.st_mtime_ns))
            self.assertEqual(source.stat().st_size, previous.st_size)
            _, second = self.run_one("Q=quiet", env=env)
            for result in (first, second):
                self.assertEqual(result["outcome"]["status"], "SCORED", result["outcome"])
                output = (Path(result["evidence"]) / "launcher.out").read_text()
                self.assertIn("ATA source bytes: b'valid fixture'", output)
                self.assertIn("CD source bytes: b'valid fixture'", output)
        with tempfile.TemporaryDirectory() as scratch:
            with self.assertRaisesRegex(ab.Harness, "cannot verify private iso-922 snapshot"):
                ab.snapshot_installer(self.args.sheep, "iso-922", Path(scratch).resolve())

    def test_installer_reused_label_cannot_score_a_prior_ramdump(self):
        self.args.profile = "newworld-e2e-v0228"
        self.args.recipe_media = Path(self.tmp.name) / "universal 922.iso"
        self.args.no_exit_ramdump = False
        self.args.keep_ramdump = True
        env = {"NS_RTC_EPOCH": "3061152000", ab.VM_PIN_NAME: ab.VM_PIN_VALUE}
        os.environ["FAKE_DUMP_WORD"] = "000a"
        _, first = self.run_one("Q=quiet", env=env)
        self.assertEqual(first["outcome"]["dserr"], "000a")
        dump = Path(first["evidence"]) / "ram-at-exit.bin"
        self.assertTrue(dump.exists())
        del os.environ["FAKE_DUMP_WORD"]
        _, missing = self.run_one("Q=quiet", env=env)
        self.args.no_exit_ramdump = True
        os.environ.update({"NS_EXIT_RAMDUMP": str(dump), "FAKE_DUMP_WORD": "000b"})
        _, disabled = self.run_one("Q=quiet", env=env)
        for result in (missing, disabled):
            self.assertEqual(result["outcome"]["status"], "SCORED", result["outcome"])
            self.assertIsNone(result["outcome"]["dserr"])
            self.assertIsNone(result["outcome"]["af0_final"])
            self.assertFalse((Path(result["evidence"]) / "ram-at-exit.bin").exists())
        self.assertEqual(len({result["evidence"] for result in (first, missing, disabled)}), 3)
        self.assertEqual(ab.read_af0_from_ramdump(dump), "000a")

    def test_installer_removes_partial_wrapper_when_preparation_is_terminated(self):
        self.args.profile = "newworld-e2e-v0228"
        self.args.recipe_media = Path(self.tmp.name) / "universal 922.iso"
        receipt = Path(self.tmp.name) / "partial-path"
        os.environ["FAKE_PREP_RECEIPT"] = str(receipt)
        _, res = self.run_one("Q=quiet")
        self.assertEqual(res["outcome"]["status"], "FATAL-HARNESS")
        partial = Path(receipt.read_text())
        self.assertFalse(partial.exists())
        self.assertFalse(partial.parent.parent.exists())

    def test_error_path_leaves_nothing_stopped_or_locked(self):
        os.environ["FAKE_READY"] = "0"
        # The harness's own "wrapper did not return" guard fires after ~1.5 s, while the
        # emulator is alive and being throttled with long stops.
        self.args.watch_cap_s = 1.5
        r, res = self.run_one("S=sigstop:300/10", timeout=60)
        o = res["outcome"]
        self.assertEqual(o["status"], "FATAL-HARNESS")
        self.assertIn("did not return", " ".join(o["errors"]))
        pid = res["identity"]["emu_pid"]
        self.assertTrue(wait_until(lambda: not ab._pid_alive(pid) or not is_stopped(pid)))
        self.assertTrue(wait_until(lambda: not ab._pid_alive(pid)),
                        "our own relay session was not terminated")
        self.assertFalse(self.args.lock_root.exists())

    def test_foreign_compiler_voids_a_quiet_arm_and_lock_carries_marker(self):
        seen_owner = {}

        def snap():
            # Read the owner file while the arm holds the lock: the marker must be there.
            seen_owner.update(ab.read_kv(self.args.lock_root / "owner"))
            return FAKE_PS_FOREIGN_CLANG
        self.args.census_ps = snap
        r, res = self.run_one("Q=quiet")
        o = res["outcome"]
        self.assertEqual(o["status"], "VOID-CONTAMINATED", o)
        self.assertIn("clang", o["void"][0])
        self.assertEqual(seen_owner.get("measurement"), "1")
        self.assertTrue(res["compiler_census"]["contaminated"])
        self.assertGreater(res["compiler_census"]["samples"]["during"], 0)
        self.assertTrue((self.evidence / "it-Q1" / "compiler-census.json").exists())
        self.assertFalse(self.args.lock_root.exists())

    def test_foreign_compiler_in_a_loaded_cell_is_recorded_not_voiding(self):
        seen_owner = {}

        def snap():
            seen_owner.update(ab.read_kv(self.args.lock_root / "owner"))
            return FAKE_PS_FOREIGN_CLANG
        self.args.census_ps = snap
        r, res = self.run_one("L=cpu:1")
        o = res["outcome"]
        self.assertEqual(o["status"], "SCORED", o)
        self.assertTrue(o["census_note"])
        self.assertEqual(r.host_hygiene_mode, "outcome-only")
        self.assertNotIn("measurement", seen_owner)

    def test_media_distinct(self):
        rs = [{"arm": {"label": "a"}, "launch_env_ata_image": "/x"},
              {"arm": {"label": "b"}, "launch_env_ata_image": "/x"},
              {"arm": {"label": "c"}, "launch_env_ata_image": "/y"}]
        self.assertEqual(len(ab.media_distinct(rs)), 1)


class RealLeaseChecker(unittest.TestCase):
    def test_loads_the_trees_checker_when_its_imports_exist(self):
        try:
            fn = ab.load_identity_checker()
        except ImportError as exc:
            self.skipTest(f"e2e stack not importable here: {exc}")
        with tempfile.TemporaryDirectory() as d:
            rd = Path(d) / "slot0" / "runs" / "r1"
            rd.mkdir(parents=True)
            (Path(d) / "slot0" / "lease").write_text(f"emu_pid=42\nstart=7\nrundir={rd}\n")
            self.assertEqual(fn(rd), (42, "7:r1"))
            (Path(d) / "slot0" / "lease").write_text(f"emu_pid=42\nstart=7\nrundir={rd}x\n")
            with self.assertRaises(Exception):
                fn(rd)

    def test_bind_lease_rules(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            rd = root / "slot3" / "runs" / "r"
            rd.mkdir(parents=True)
            lease = root / "slot3" / "lease"
            tgt = spawn_target()
            try:
                lease.write_text(f"label=other\nstart=100\nemu_pid={tgt.pid}\nrundir={rd}\n")
                self.assertIsNone(ab.bind_lease(root, 3, "mine", 100, lease_checker, Path("x"), False))
                lease.write_text(f"label=mine\nstart=99\nemu_pid={tgt.pid}\nrundir={rd}\n")
                self.assertIsNone(ab.bind_lease(root, 3, "mine", 100, lease_checker, Path("x"), False))
                lease.write_text(f"label=mine\nstart=100\nrundir={rd}\n")
                self.assertIsNone(ab.bind_lease(root, 3, "mine", 100, lease_checker, Path("x"), False))
                lease.write_text(f"label=mine\nstart=100\nemu_pid={tgt.pid}\nrundir={rd}/\n")
                with self.assertRaises(ab.Harness):
                    ab.bind_lease(root, 3, "mine", 100, lease_checker, Path("x"), False)
                lease.write_text(f"label=mine\nstart=100\nemu_pid={tgt.pid}\nrundir={rd}\nwrapper_pid=1\n")
                ident = ab.bind_lease(root, 3, "mine", 100, lease_checker, Path("x"), False)
                self.assertEqual(ident.emu_pid, tgt.pid)
                with self.assertRaises(ab.Harness):   # binary mismatch
                    ab.bind_lease(root, 3, "mine", 100, lease_checker, Path("/bin/false"), True)
            finally:
                tgt.kill()
                tgt.wait(timeout=30)
            with self.assertRaises(ab.Harness):       # emu_pid not alive
                ab.bind_lease(root, 3, "mine", 100, lease_checker, Path("x"), False)



class BinStore(unittest.TestCase):
    """#2081 item 2: a matrix runs the exact bytes it registered, from a read-only store copy."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.t = Path(self.tmp.name)
        self.src = self.t / "SheepShaver"
        self.src.write_bytes(b"\x7fELF fake emulator v1")
        self.store = self.t / "store"

    def tearDown(self):
        for p in self.store.rglob("*"):
            if p.is_file():
                p.chmod(0o644)
        self.tmp.cleanup()

    def test_copy_is_content_addressed_and_read_only(self):
        dest, digest = ab.snapshot_binary(self.src, self.store)
        self.assertEqual(dest, self.store / digest / "SheepShaver")
        self.assertEqual(dest.read_bytes(), self.src.read_bytes())
        self.assertEqual(ab.sha256_file(dest), digest)
        self.assertEqual(dest.stat().st_mode & 0o222, 0, "store copy must not be writable")

    def test_rebuilding_the_checkout_does_not_change_the_registered_copy(self):
        dest, digest = ab.snapshot_binary(self.src, self.store)
        self.src.write_bytes(b"\x7fELF fake emulator v2 (rebuilt mid-matrix)")
        self.assertEqual(ab.sha256_file(dest), digest)
        dest2, digest2 = ab.snapshot_binary(self.src, self.store)
        self.assertNotEqual(digest2, digest)
        self.assertNotEqual(dest2, dest)

    def test_identical_content_reuses_the_entry(self):
        a, _ = ab.snapshot_binary(self.src, self.store)
        b, _ = ab.snapshot_binary(self.src, self.store)
        self.assertEqual(a, b)
        self.assertEqual(len(list(self.store.iterdir())), 1)

    def test_a_corrupted_entry_is_refused_not_run(self):
        dest, _ = ab.snapshot_binary(self.src, self.store)
        dest.chmod(0o644)
        dest.write_bytes(b"tampered")
        with self.assertRaises(ab.Harness):
            ab.snapshot_binary(self.src, self.store)

    def test_real_runs_pass_the_stored_binary_to_the_launcher(self):
        src = (HERE / "ns-load-ab").read_text()
        self.assertIn('argv += ["--binary", str(self.a.binary)]', src)
        self.assertIn('if not getattr(self.a, "no_bin_store", True):', src)


class VmPolicyPin(unittest.TestCase):
    """#3451: a load A/B pins NS_M18_GUEST_VM_OFF=1 unless a VM arm is declared elsewhere."""

    def test_pins_by_default_and_never_overrides_a_declared_arm(self):
        cond = types.SimpleNamespace(env={})
        env = {}
        self.assertTrue(ab.pin_vm_policy(env, [cond], "newworld-native-product-v0228", None))
        self.assertEqual(env["NS_M18_GUEST_VM_OFF"], "1")
        for env, conds, profile, vm_arm in (
                ({}, [cond], "newworld-native-product-v0228", "guest-on"),
                ({"NS_M18_GUEST_VM_OFF": "0"}, [cond], "newworld-native-product-v0228", None),
                ({}, [types.SimpleNamespace(env={"NS_M18_GUEST_VM_OFF": "0"})],
                 "newworld-native-product-v0228", None),
                ({}, [cond], "heavy-finder-v0227-vmon", None)):
            before = dict(env)
            self.assertFalse(ab.pin_vm_policy(env, conds, profile, vm_arm))
            self.assertEqual(env, before)


if __name__ == "__main__":
    unittest.main()
