#!/usr/bin/env python3
"""test_ns_loadgate.py -- offline contract for tools/ns-loadgate.sh.

WHAT THIS POLICES.  The gate's whole value is that it REFUSES.  Earlier copied
recipes accepted a loaded host after a timeout, so these assertions cover the
refusal, the field it refuses on, the opt-out, the during-run record and the
machine-readability of the verdict -- not a threshold calibration.

NO HOST LOAD IS CONSUMED.  `NS_LOADGATE_LOADAVG_CMD` and
`NS_LOADGATE_CPUIDLE_CMD` inject a fixed reading, so every branch is exercised
deterministically on any host, including a busy CI runner.  That is also why
these tests may not be read as evidence about the real host: they certify the
DECISION LOGIC, not the sensor.

DELIBERATE LIMIT: this does not test `sysctl -n vm.loadavg` parsing against a
live kernel.  It tests the parser against the exact byte layout macOS emits
(`{ 45.88 84.46 74.05 }`), which is the part that can silently drift.
"""

import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
GATE = os.path.join(HERE, "diagnostics/ns-loadgate.sh")

# Fixed triples exercise the policy's metric partition deterministically. They
# are test inputs, not measured guest outcomes or calibration evidence.
# (label, load1, load5, load15)
PARTITION_FIXTURES = (
    ("quiet", 2.83, 2.68, 2.85),
    ("high-a", 5.11, 8.90, 9.22),
    ("high-b", 5.70, 12.39, 10.26),
    ("high-c", 13.97, 28.37, 29.86),
)


def run_gate(args, loadavg="{ 1.00 1.00 1.00 }", env=None, cpuidle="d d 99 1.00 2.00 3.00"):
    e = dict(os.environ)
    e["NS_LOADGATE_LOADAVG_CMD"] = "echo '%s'" % loadavg
    e["NS_LOADGATE_CPUIDLE_CMD"] = "echo '%s'" % cpuidle
    # Keep the suite fast; the wait/poll cadence is not what is under test.
    e.setdefault("NS_LOADGATE_WAIT", "1")
    e.setdefault("NS_LOADGATE_POLL", "1")
    # These cases exercise threshold/metric/denominator logic, not the #1653
    # consecutive-sample guard, and run with a 1 s cap -- so they cannot collect
    # 3 samples. The guard has its own cases in ConsecutiveGuard below.
    e.setdefault("NS_LOADGATE_CONSEC", "1")
    for k in ("NS_LOADGATE_MAX", "NS_LOADGATE_METRIC", "NS_LOADGATE_ACCEPT_HIGH",
              "NS_LOADGATE_LOG", "NS_LOADGATE_MODE", "NS_LOADGATE_PID",
              "NS_LOADGATE_V2_CMD", "NS_LOADGATE_V2_INTERVAL"):
        e.pop(k, None)
    e.update(env or {})
    p = subprocess.run(["/bin/sh", GATE] + args, env=e, capture_output=True, text=True, timeout=120)
    return p


def verdict_fields(text):
    """Parse the one machine-readable `[LOADGATE] verdict=...` line into a dict."""
    for line in text.splitlines():
        if line.startswith("[LOADGATE] verdict="):
            out = {}
            for token in line[len("[LOADGATE] "):].split():
                if "=" in token:
                    k, v = token.split("=", 1)
                    out[k] = v
            return out
    return None


class DefaultsTest(unittest.TestCase):
    def test_defaults_are_load5_and_4(self):
        # Quiet enough for load1 and load15 but NOT for load5: only a gate that
        # reads the 5-minute field can refuse this fixed test input.
        p = run_gate(["wait"], loadavg="{ 5.70 12.39 10.26 }")
        self.assertEqual(p.returncode, 3, p.stdout + p.stderr)
        v = verdict_fields(p.stdout)
        self.assertEqual(v["metric"], "load5")
        self.assertEqual(v["threshold"], "4")
        self.assertEqual(v["verdict"], "REFUSED")

    def test_metric_and_threshold_are_overridable(self):
        p = run_gate(["wait"], loadavg="{ 5.70 12.39 10.26 }",
                     env={"NS_LOADGATE_METRIC": "load1", "NS_LOADGATE_MAX": "6"})
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        v = verdict_fields(p.stdout)
        self.assertEqual((v["metric"], v["threshold"], v["verdict"]), ("load1", "6", "PASS"))

    def test_rejects_a_metric_that_is_not_a_load_field(self):
        p = run_gate(["wait"], env={"NS_LOADGATE_METRIC": "load3"})
        self.assertEqual(p.returncode, 2)
        self.assertIn("load1, load5 or load15", p.stderr)


class PartitionTest(unittest.TestCase):
    """The standing policy must partition fixed load triples deterministically."""

    def test_default_gate_admits_only_the_quiet_fixture(self):
        admitted = []
        for label, l1, l5, l15 in PARTITION_FIXTURES:
            p = run_gate(["wait"], loadavg="{ %.2f %.2f %.2f }" % (l1, l5, l15))
            self.assertIn(p.returncode, (0, 3), p.stdout + p.stderr)
            if p.returncode == 0:
                admitted.append(label)
        self.assertEqual(admitted, ["quiet"])

    def test_the_old_gate_would_have_admitted_three_of_the_four(self):
        # The superseded `load1 <= 6` policy admits fixed inputs whose load5
        # remains above the standing bound; this is metric-partition coverage,
        # not a claim about guest outcomes.
        admitted = []
        for label, l1, l5, l15 in PARTITION_FIXTURES:
            p = run_gate(["wait"], loadavg="{ %.2f %.2f %.2f }" % (l1, l5, l15),
                         env={"NS_LOADGATE_METRIC": "load1", "NS_LOADGATE_MAX": "6"})
            if p.returncode == 0:
                admitted.append(label)
        self.assertEqual(admitted,
                         ["quiet", "high-a", "high-b"])


class RefusalTest(unittest.TestCase):
    def test_sustained_high_load_refuses_nonzero(self):
        p = run_gate(["wait"], loadavg="{ 66.00 28.37 29.86 }")
        self.assertEqual(p.returncode, 3, p.stdout + p.stderr)
        self.assertIn("REFUSING", p.stdout)
        self.assertEqual(verdict_fields(p.stdout)["verdict"], "REFUSED")

    def test_low_load_passes_zero(self):
        p = run_gate(["wait"], loadavg="{ 2.83 2.68 2.85 }")
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        v = verdict_fields(p.stdout)
        self.assertEqual(v["verdict"], "PASS")
        self.assertEqual(v["observed"], "2.68")

    def test_opt_out_proceeds_but_says_the_regime_is_unknown(self):
        p = run_gate(["wait"], loadavg="{ 66.00 28.37 29.86 }",
                     env={"NS_LOADGATE_ACCEPT_HIGH": "1"})
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        v = verdict_fields(p.stdout)
        self.assertEqual(v["verdict"], "ACCEPTED-HIGH")
        self.assertEqual(v["accept_high"], "1")
        self.assertIn("UNKNOWN regime", p.stdout)

    def test_opt_out_does_not_relabel_a_genuinely_quiet_host(self):
        p = run_gate(["wait"], loadavg="{ 2.83 2.68 2.85 }",
                     env={"NS_LOADGATE_ACCEPT_HIGH": "1"})
        self.assertEqual(verdict_fields(p.stdout)["verdict"], "PASS")


class DenominatorTest(unittest.TestCase):
    def test_verdict_reports_samples_min_mean_max_and_threshold(self):
        p = run_gate(["wait"], loadavg="{ 9.00 9.00 9.00 }",
                     env={"NS_LOADGATE_WAIT": "2", "NS_LOADGATE_POLL": "1"})
        v = verdict_fields(p.stdout)
        self.assertGreaterEqual(int(v["samples"]), 2)
        for key in ("min", "mean", "max", "threshold", "metric", "waited_s",
                    "wait_cap_s", "poll_s", "observed"):
            self.assertIn(key, v)
        self.assertEqual(float(v["min"]), 9.0)
        self.assertEqual(float(v["max"]), 9.0)

    def test_verdict_line_is_machine_readable_key_value(self):
        p = run_gate(["wait"], loadavg="{ 1.00 1.00 1.00 }")
        lines = [l for l in p.stdout.splitlines() if l.startswith("[LOADGATE] verdict=")]
        self.assertEqual(len(lines), 1, p.stdout)
        tokens = lines[0][len("[LOADGATE] "):].split()
        self.assertTrue(all("=" in t for t in tokens), lines[0])
        self.assertTrue(all(len(t.split("=")) == 2 for t in tokens), lines[0])

    def test_sample_line_records_all_three_averages(self):
        p = run_gate(["sample"], loadavg="{ 45.88 84.46 74.05 }")
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        line = [l for l in p.stdout.splitlines() if l.startswith("[LOADGATE-SAMPLE]")][0]
        for token in ("load1=45.88", "load5=84.46", "load15=74.05", "phase=pre", "cpu_idle=99"):
            self.assertIn(token, line)

    def test_missing_cpu_idle_does_not_refuse_a_quiet_host(self):
        # A side-record that cannot be read must not become a refusal.
        p = run_gate(["wait"], loadavg="{ 1.00 1.00 1.00 }", cpuidle="")
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)


class DuringRunTest(unittest.TestCase):
    def _log_with(self, readings):
        d = tempfile.mkdtemp()
        log = os.path.join(d, "loadgate.log")
        for r in readings:
            p = run_gate(["sample", "--phase", "during", "--log", log], loadavg=r)
            self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        return log

    def test_quiet_run_reports_quiet(self):
        log = self._log_with(["{ 1.00 1.00 1.00 }", "{ 2.00 2.00 2.00 }"])
        p = run_gate(["report", "--log", log, "--phase", "during"])
        self.assertEqual(p.returncode, 0)
        v = verdict_fields(p.stdout)
        self.assertEqual(v["verdict"], "QUIET")
        self.assertEqual(v["samples"], "2")

    def test_invasion_mid_run_is_recorded_and_flagged(self):
        log = self._log_with(["{ 1.00 1.00 1.00 }", "{ 40.00 19.00 9.00 }",
                              "{ 2.00 3.00 5.00 }"])
        p = run_gate(["report", "--log", log, "--phase", "during"])
        v = verdict_fields(p.stdout)
        self.assertEqual(v["verdict"], "INVADED")
        self.assertEqual(v["samples"], "3")
        self.assertEqual(float(v["max"]), 19.0)
        self.assertEqual(float(v["min"]), 1.0)
        # The per-sample record must survive, not just the summary.
        with open(log) as fh:
            self.assertEqual(fh.read().count("[LOADGATE-SAMPLE]"), 3)

    def test_report_never_voids_the_run(self):
        # Voiding is the caller's pre-registered decision.  An INVADED report
        # must stay exit 0, or a wrapper would kill a boot it did not start.
        log = self._log_with(["{ 99.00 99.00 99.00 }"])
        p = run_gate(["report", "--log", log, "--phase", "during"])
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertIn("this gate does not void it", p.stdout)

    def test_max_compares_numerically_not_as_strings(self):
        # "9.00" sorts above "19.00" as a string; that would hide the invasion.
        log = self._log_with(["{ 9.00 9.00 9.00 }", "{ 19.00 19.00 19.00 }"])
        p = run_gate(["report", "--log", log, "--phase", "during"])
        self.assertEqual(float(verdict_fields(p.stdout)["max"]), 19.0)

    def test_no_samples_is_unmeasured_not_quiet(self):
        log = self._log_with(["{ 1.00 1.00 1.00 }"])
        p = run_gate(["report", "--log", log, "--phase", "pre"])
        v = verdict_fields(p.stdout)
        self.assertEqual(v["verdict"], "UNMEASURED")
        self.assertEqual(v["samples"], "0")
        self.assertIn("NOT a report of a quiet host", p.stdout)

    def test_monitor_self_terminates_and_appends(self):
        d = tempfile.mkdtemp()
        log = os.path.join(d, "m.log")
        p = run_gate(["monitor", "--log", log, "--interval", "1", "--duration", "2"],
                     loadavg="{ 1.00 1.00 1.00 }")
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        with open(log) as fh:
            self.assertGreaterEqual(fh.read().count("[LOADGATE-SAMPLE]"), 2)

    def test_monitor_requires_a_log(self):
        p = run_gate(["monitor", "--duration", "1"])
        self.assertEqual(p.returncode, 2)
        self.assertIn("needs --log", p.stderr)


class ParsingTest(unittest.TestCase):
    def test_parses_the_exact_sysctl_byte_layout(self):
        p = run_gate(["sample"], loadavg="{ 45.88 84.46 74.05 }")
        self.assertIn("load5=84.46", p.stdout)

    def test_parses_an_uptime_style_tail(self):
        p = run_gate(["sample"],
                     loadavg="9:45  up 35 days, 13 users, load averages: 2.83 2.68 2.85")
        self.assertIn("load1=2.83", p.stdout)
        self.assertIn("load5=2.68", p.stdout)

    def test_an_unreadable_source_refuses_rather_than_assuming_quiet(self):
        p = run_gate(["wait"], loadavg="")
        self.assertEqual(p.returncode, 2, p.stdout + p.stderr)
        self.assertIn("could not read a load average", p.stderr)


class LiveSensorTest(unittest.TestCase):
    """The one thing the injected reading cannot certify: the real sensor.

    Every other test in this file replaces `sysctl -n vm.loadavg`, so none of
    them would notice the default source going away or changing format. This
    one reads the host for real -- it is read-only, consumes no boot, and is
    skipped off macOS because `vm.loadavg` is a Darwin sysctl and CI runs Linux.
    It asserts the SHAPE of the reading, never a value: asserting the host is
    quiet in CI would be a test of the runner, not of this script.
    """

    @unittest.skipUnless(sys.platform == "darwin", "vm.loadavg is a Darwin sysctl")
    def test_the_default_source_yields_three_parsable_averages(self):
        e = dict(os.environ)
        for k in list(e):
            if k.startswith("NS_LOADGATE_"):
                e.pop(k)
        p = subprocess.run(["/bin/sh", GATE, "sample"], env=e,
                           capture_output=True, text=True, timeout=120)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        line = [l for l in p.stdout.splitlines() if l.startswith("[LOADGATE-SAMPLE]")][0]
        fields = dict(t.split("=", 1) for t in line.split() if "=" in t)
        for key in ("load1", "load5", "load15"):
            self.assertIn(key, fields, line)
            float(fields[key])  # raises, and fails the test, if it is not a number


class DocumentationTest(unittest.TestCase):
    def test_the_threshold_rationale_states_policy_and_withdrawals(self):
        # The threshold is a conservative policy bound, not a calibration from
        # withdrawn guest progress data.  Keep its rationale honest without
        # weakening the separate default/refusal decision tests above.
        with open(GATE) as fh:
            text = fh.read()
        for token in (
                "load5",
                "standing conservative policy bound",
                "not a fitted boundary",
                "sel 9 VMMarkCleanUnused",
                "not evidence for this threshold",
                "progress rung was retracted",
                "K2 is not calibration evidence",
                "never canonically gated",
                "Quote the verdict receipt for a run"):
            self.assertIn(token, text)
        for withdrawn_token in ("7,499", "6,473", "2,876", "i1647-rebase"):
            self.assertNotIn(withdrawn_token, text)

    def test_the_file_states_what_it_does_not_establish(self):
        with open(GATE) as fh:
            text = fh.read()
        self.assertIn("WHAT THIS GATE DOES NOT ESTABLISH", text)
        self.assertIn("PROXY", text)


class ConsecutiveGuard(unittest.TestCase):
    """#1653: one sub-threshold sample is not a quiet host.

    MEASURED 2026-09-18: `wait` passed on a SINGLE reading of exactly 4.00 while
    the 5-minute average was still decaying through the threshold. Load then went
    3.04 -> 34.15 in under four minutes and invaded the boot, voiding it.
    """

    def test_quiet_and_falling_passes_after_consecutive_samples(self):
        # load1 below load5 => falling. Should PASS once CONSEC samples agree.
        p = run_gate(["wait"], loadavg="{ 1.00 2.00 3.00 }",
                     env={"NS_LOADGATE_CONSEC": "3", "NS_LOADGATE_WAIT": "30"})
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertEqual(verdict_fields(p.stdout + p.stderr).get("verdict"), "PASS")

    def test_a_single_sub_threshold_sample_is_not_enough(self):
        """The exact defect: one reading at the threshold must not pass on its own."""
        p = run_gate(["wait"], loadavg="{ 1.00 4.00 4.75 }",
                     env={"NS_LOADGATE_CONSEC": "3", "NS_LOADGATE_WAIT": "1",
                          "NS_LOADGATE_POLL": "5"})
        self.assertNotEqual(p.returncode, 0,
                            "one sample at the threshold passed; that is the #1653 defect")


class V2ModeTest(unittest.TestCase):
    """v2 dynamic P-core occupancy and RUSAGE_INFO_V4 mode + v1 schema preservation."""

    def test_v1_default_output_validates_against_load_contract(self):
        import importlib.util
        contract_path = os.path.join(HERE, "experimental", "wp4-dec-api-shape", "load_contract.py")
        spec = importlib.util.spec_from_file_location("load_contract", contract_path)
        load_contract = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(load_contract)

        with tempfile.TemporaryDirectory() as d:
            log = os.path.join(d, "v1.log")
            for phase in ("pre", "during", "post"):
                p = run_gate(["sample", "--phase", phase, "--log", log],
                             loadavg="{ 2.50 2.60 2.70 }")
                self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
            rep = run_gate(["report", "--phase", "during", "--log", log])
            self.assertEqual(rep.returncode, 0, rep.stdout + rep.stderr)
            with open(log) as fh:
                parsed = load_contract.validate(fh.read())
            self.assertEqual(parsed["during_report"]["verdict"], "QUIET")

    def test_v2_passes_immediately_even_with_decaying_load5_above_4(self):
        for mode in ("v2", "pcore_v2"):
            with self.subTest(mode=mode):
                p = run_gate(
                    ["wait"],
                    loadavg="{ 18.50 22.40 15.10 }",
                    env={
                        "NS_LOADGATE_MODE": mode,
                        "NS_LOADGATE_WAIT": "10",
                        "NS_LOADGATE_CONSEC": "2",
                        "NS_LOADGATE_POLL": "0",
                        "NS_LOADGATE_V2_CMD": (
                            "echo 'pcore_busy_pct=15.00 pcore_non_self_busy=12.50 "
                            "overall_idle_pct=85.00 pcore_cores=6,7,8,9'"
                        ),
                    },
                )
                self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
                v = verdict_fields(p.stdout)
                self.assertEqual(v["verdict"], "PASS")
                self.assertEqual(v["metric"], "pcore_non_self_busy")
                self.assertEqual(v["threshold"], "75")

    def test_v2_pid_starvation_confounded_refuses_even_when_pcore_low(self):
        p = run_gate(
            ["wait", "--mode", "v2", "--pid", "1234"],
            loadavg="{ 2.00 2.00 2.00 }",
            env={
                "NS_LOADGATE_WAIT": "1",
                "NS_LOADGATE_POLL": "1",
                "NS_LOADGATE_CONSEC": "1",
                "NS_LOADGATE_V2_CMD": (
                    "echo 'pcore_busy_pct=35.00 pcore_non_self_busy=30.00 "
                    "overall_idle_pct=65.00 pcore_cores=6,7,8,9 "
                    "emu_pid=1234 cpu_share=0.2500 starvation=0.4500 confounded=1'"
                ),
            },
        )
        self.assertEqual(p.returncode, 3, p.stdout + p.stderr)
        self.assertEqual(verdict_fields(p.stdout)["verdict"], "REFUSED")

    def test_v2_pcore_above_75_refuses(self):
        p = run_gate(
            ["wait", "--mode", "v2"],
            loadavg="{ 1.00 1.00 1.00 }",
            env={
                "NS_LOADGATE_WAIT": "1",
                "NS_LOADGATE_POLL": "1",
                "NS_LOADGATE_CONSEC": "1",
                "NS_LOADGATE_V2_CMD": (
                    "echo 'pcore_busy_pct=85.00 pcore_non_self_busy=80.00 "
                    "overall_idle_pct=15.00 pcore_cores=6,7,8,9'"
                ),
            },
        )
        self.assertEqual(p.returncode, 3, p.stdout + p.stderr)
        self.assertEqual(verdict_fields(p.stdout)["verdict"], "REFUSED")

    def test_v2_unreadable_telemetry_fails_closed(self):
        for bad_cmd in ("true", "echo 'pcore_busy_pct=na pcore_non_self_busy=na'"):
            p = run_gate(
                ["wait", "--mode", "v2"],
                env={"NS_LOADGATE_V2_CMD": bad_cmd},
            )
            self.assertEqual(p.returncode, 2, p.stdout + p.stderr)

    def test_v2_report_flags_confounded_pid_sample_as_invaded(self):
        with tempfile.TemporaryDirectory() as d:
            log = os.path.join(d, "v2.log")
            p = run_gate(
                ["sample", "--mode", "v2", "--pid", "1234", "--phase", "during", "--log", log],
                env={
                    "NS_LOADGATE_V2_CMD": (
                        "echo 'pcore_busy_pct=35.00 pcore_non_self_busy=30.00 "
                        "overall_idle_pct=65.00 pcore_cores=6,7,8,9 "
                        "emu_pid=1234 cpu_share=0.2500 starvation=0.4500 confounded=1'"
                    ),
                },
            )
            self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
            rep = run_gate(["report", "--mode", "v2", "--phase", "during", "--log", log])
            self.assertEqual(rep.returncode, 0, rep.stdout + rep.stderr)
            self.assertEqual(verdict_fields(rep.stdout)["verdict"], "INVADED")

    @unittest.skipUnless(sys.platform == "darwin", "Mach/IODeviceTree telemetry is macOS-only")
    def test_live_v2_sample_emits_dynamic_pcores(self):
        e = dict(os.environ)
        for k in list(e):
            if k.startswith("NS_LOADGATE_"):
                e.pop(k)
        p = subprocess.run(
            ["/bin/sh", GATE, "sample", "--mode", "v2"],
            env={**e, "NS_LOADGATE_V2_INTERVAL": "0.05"},
            capture_output=True, text=True, timeout=60,
        )
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        line = [l for l in p.stdout.splitlines() if l.startswith("[LOADGATE-SAMPLE]")][0]
        fields = dict(t.split("=", 1) for t in line.split() if "=" in t)
        self.assertEqual(fields.get("mode"), "v2")
        self.assertIn("pcore_cores", fields)
        float(fields["pcore_busy_pct"])
        float(fields["pcore_non_self_busy"])


if __name__ == "__main__":
    unittest.main()
