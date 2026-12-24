#!/usr/bin/env python3
"""test_ss_phase_score.py -- gate for the #1608 work-axis scorer.

WHAT A GREEN RESULT CERTIFIES: that a count taken while a selector was still
issuing is rendered as a LOWER BOUND and never as a deficit, that the $FE06
ordinal is read from the log rather than recomputed, and that a log carrying no
cumulative work clock reports UNAVAILABLE instead of zero.

WHAT IT DOES NOT CERTIFY: anything about the guest.  Equal ordinals across two
runs mean they reached the same point in the SELECTOR schedule; this file
cannot and does not check that claim, which belongs to the boot evidence.
"""

import importlib.util
import os
import unittest

_HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
_SPEC = importlib.util.spec_from_file_location(
    "ss_phase_score", os.path.join(_HERE, "diagnostics/ss-phase-score.py"))
sps = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(sps)


PHASE_LOG = """\
[VM-SEL-CENSUS] POST TOTALS bridge_arrivals=400 selector_calls_fe06=300 ambient_fe0a=100 out_of_range=0
[PHASE] POST STREAM first{ms=10 call=1 work=500} last{ms=900 call=300 work=9000} fe06_calls=300 fe0a_calls=100 window_end_ms=1000 quiet_at_end_ms=100
[PHASE] POST sel= 3 VMIsResident             calls=200 first{ms=10 call=1 work=500 a0=00000001} last{ms=400 call=200 work=4000 a0=00000002} a0_range=[00000001..00000002] at_cut=quiet-before-cut
[PHASE] POST sel= 9 VMMarkCleanUnused        calls=100 first{ms=500 call=201 work=5000 a0=0003f4ea} last{ms=900 call=300 work=9000 a0=0003ef43} a0_range=[0003ef43..0003f4eb] at_cut=LIVE(count is a LOWER BOUND)
"""

# Same arm, cut earlier: sel 9 never reached.
PHASE_LOG_CUT = """\
[VM-SEL-CENSUS] POST TOTALS bridge_arrivals=250 selector_calls_fe06=150 ambient_fe0a=100 out_of_range=0
[PHASE] POST STREAM first{ms=10 call=1 work=500} last{ms=800 call=150 work=3000} fe06_calls=150 fe0a_calls=100 window_end_ms=900 quiet_at_end_ms=100
[PHASE] POST sel= 3 VMIsResident             calls=150 first{ms=10 call=1 work=500 a0=00000001} last{ms=800 call=150 work=3000 a0=00000002} a0_range=[00000001..00000002] at_cut=LIVE(count is a LOWER BOUND)
"""

LEGACY_LOG = """\
[VM-SEL-CENSUS] FIRST POST sel= 3 VMIsResident ms=5239 call=738 d1=00000fff a0=00007e20 a1=081de3ff r24=002d51b4
[VM-SEL-CENSUS] FIRST POST sel= 9 VMMarkCleanUnused ms=163574 call=290863 d1=00000001 a0=0003f4ea a1=002d51f0 r24=002d51f8
[VM-SEL-CENSUS] POST TOTALS bridge_arrivals=450433 selector_calls_fe06=383942 ambient_fe0a=66491 out_of_range=0
[VM-SEL-CENSUS] POST sel= 3 VMIsResident calls=231817 ambient_fe0a=1
[VM-SEL-CENSUS] POST sel= 9 VMMarkCleanUnused calls=7499 ambient_fe0a=31747
"""


def _write(tmp, name, body):
    p = os.path.join(tmp, name)
    with open(p, "w") as fh:
        fh.write(body)
    return p


class PhaseParse(unittest.TestCase):
    def setUp(self):
        import tempfile
        self.tmp = tempfile.mkdtemp()

    def test_phase_rows_carry_both_axes(self):
        r = sps.parse(_write(self.tmp, "a.log", PHASE_LOG))
        self.assertEqual(r.source, "[PHASE]")
        self.assertEqual(r.stream_calls, 300)
        self.assertEqual(r.stream_work, 9000)
        self.assertEqual(r.sel[9]["first_call"], 201)
        self.assertEqual(r.sel[9]["first_work"], 5000)
        self.assertEqual(r.sel[3]["calls"], 200)

    def test_live_at_cut_is_the_last_ordinal_and_only_that(self):
        """The one predicate the whole receipt turns on.

        sel 9 owns the window's last arrival, so its count is a lower bound;
        sel 3 stopped earlier, so its count is complete for this window.
        """
        r = sps.parse(_write(self.tmp, "a.log", PHASE_LOG))
        self.assertTrue(r.live_at_cut(9))
        self.assertFalse(r.live_at_cut(3))

    def test_a_live_count_is_never_rendered_exact(self):
        r = sps.parse(_write(self.tmp, "a.log", PHASE_LOG))
        n, exact = r.count_at(9, 300)
        self.assertEqual(n, 100)
        self.assertFalse(exact)
        n, exact = r.count_at(3, 300)
        self.assertEqual((n, exact), (200, True))

    def test_a_run_that_never_reached_the_ordinal_is_not_a_zero(self):
        """#1608's actual error, pinned.

        The short run has sel 9 = 0. Scored at the LONG run's ordinal that zero
        is not a measurement: the run never got there. `exact=False` is what
        stops it being published as a regression.
        """
        cut = sps.parse(_write(self.tmp, "b.log", PHASE_LOG_CUT))
        n, exact = cut.count_at(9, 300)
        self.assertEqual(n, 0)
        self.assertFalse(exact)
        # ...and at its OWN terminal ordinal the same absence is measured.
        n, exact = cut.count_at(9, 150)
        self.assertEqual((n, exact), (0, True))

    def test_common_ordinal_is_the_smallest_terminal(self):
        a = sps.parse(_write(self.tmp, "a.log", PHASE_LOG))
        b = sps.parse(_write(self.tmp, "b.log", PHASE_LOG_CUT))
        lines = "\n".join(sps.report([a, b]))
        self.assertIn("common ordinal = 150", lines)

    def test_legacy_log_scores_on_call_and_says_work_unavailable(self):
        r = sps.parse(_write(self.tmp, "l.log", LEGACY_LOG))
        self.assertEqual(r.source, "legacy")
        self.assertEqual(r.sel[9]["first_call"], 290863)
        self.assertEqual(r.stream_calls, 383942)
        self.assertIsNone(r.stream_work)
        lines = "\n".join(sps.report([r]))
        self.assertIn("terminal_work=UNAVAILABLE", lines)
        self.assertNotIn("terminal_work=0", lines)

    def test_legacy_exactness_is_unknown_not_assumed(self):
        """A legacy log has no per-selector last_call.

        Treating that as "quiet before the cut" would resurrect the exact
        over-claim this tool exists to prevent, so unknown is reported as
        not-exact.
        """
        r = sps.parse(_write(self.tmp, "l.log", LEGACY_LOG))
        self.assertIsNone(r.live_at_cut(9))
        self.assertFalse(r.count_at(9, 383942)[1])

    def test_no_ordinal_anywhere_refuses_rather_than_equating(self):
        p = _write(self.tmp, "empty.log", "nothing here\n")
        lines = "\n".join(sps.report([sps.parse(p)]))
        self.assertIn("REFUSED", lines)
        self.assertIn("UNMEASURED", lines)


if __name__ == "__main__":
    unittest.main()
