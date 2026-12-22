#!/usr/bin/env python3
"""Offline unit tests for lane-visibility-audit.py (schema v2, source-derived).

Run: python3 SheepShaver/tools/test_lane_visibility_audit.py
No emulator, no assets, no GUI.

The negative cases matter more than the positive one: a gate that cannot go red
is not a gate.  Each `test_detects_*` below is a mutation that MUST be reported.
End-to-end mutation coverage (including the two historical mis-declarations,
classified KILLED / SURVIVED / STRUCTURAL / BROKEN) lives in
`lane-visibility-audit-test.py`; this file pins the internals against a
miniature dispatcher.
"""
import importlib.util
import io
import json
import os
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
_spec = importlib.util.spec_from_file_location(
    "lva", os.path.join(HERE, "diagnostics/lane-visibility-audit.py"))
lva = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(lva)

# A miniature dispatcher carrying every structural feature the real one has:
# the five lane anchors in order, a block_observers-guarded bank, an ungated
# site wedged between two guarded banks (the ns_progress_hwm_record shape),
# a survivor with sites in two lanes, a precondition-guarded interp site, an
# INDIRECT instrument reached only through a host (the ns_systraj_record shape),
# and a NON-observers `__builtin_expect(pred, false)` guard that must not be
# mistaken for the bank.
FIXTURE = """
static void ns_hosted(uint32_t v) { fprintf(stderr, "[HOSTED] %u\\n", v); }

static void ns_single_guarded(uint32_t v) { ns_hosted(v); }

void powerpc_cpu::execute(uint32 entry)
{
	if (use_jit) {
		for (;;) {
			const bool block_observers = ns_m18_block_observers_armed();
			if (__builtin_expect(block_observers, false)) {
			ns_ring_record(gpr(24));
			ns_reach_record(gpr(24));
			}
			ns_hwm_record(gpr(24));
			if (__builtin_expect(s_some_other_state != 0, false))
				ns_not_in_the_bank(gpr(24));
			if (__builtin_expect(block_observers, false))
				ns_single_guarded(gpr(24));
		}
	}
  skip_jit:
	for (;;) {
		ns_store_observe(pc());
	}
  do_instruction_jit:
	ns_receipt_entry("ijit", pc());
  do_interpret:
	ns_store_observe(pc());
	if (other_scope) {
		ns_reach_record(gpr(24));
	}
	ns_receipt_entry("isi-interp", pc());
}
void powerpc_cpu::execute()
{
}
"""


def site(lane, gated, via=()):
    return {"lane": lane, "via": list(via), "gated": gated}


BASE_MANIFEST = {
    "_schema": 3,
    "instruments": {
        "ns_ring_record": {"lanes": ["legacy-jit"], "block_observers_gated": True,
                           "sites": [site("legacy-jit", True)]},
        "ns_reach_record": {"lanes": ["interp", "legacy-jit"],
                            "block_observers_gated": "mixed",
                            "lane_conditions": {"interp": "other_scope"},
                            "sites": [site("interp", False),
                                      site("legacy-jit", True)]},
        "ns_hwm_record": {"lanes": ["legacy-jit"], "block_observers_gated": False,
                          "sites": [site("legacy-jit", False)]},
        "ns_not_in_the_bank": {"lanes": ["legacy-jit"],
                               "block_observers_gated": False,
                               "sites": [site("legacy-jit", False)]},
        "ns_single_guarded": {"lanes": ["legacy-jit"], "block_observers_gated": True,
                              "sites": [site("legacy-jit", True)]},
        "ns_store_observe": {"lanes": ["decode-cache", "interp"],
                             "block_observers_gated": False,
                             "sites": [site("decode-cache", False),
                                       site("interp", False)]},
        "ns_receipt_entry": {"lanes": ["interp", "postpublish-ijit"],
                             "block_observers_gated": False,
                             "sites": [site("interp", False),
                                       site("postpublish-ijit", False)]},
        "ns_hosted": {"lanes": ["legacy-jit"], "hosted_by": ["ns_single_guarded"],
                      "block_observers_gated": True,
                      "sites": [site("legacy-jit", True, ["ns_single_guarded"])]},
    },
    "not_instruments": {
        "ns_m18_block_observers_armed":
            "the observers gate itself, read to decide whether to call observers",
    },
    "unreviewed": [],
}


def run(source=FIXTURE, manifest=None):
    """-> (problems, unverified, derived, model).  Raises AuditError on a
    structural failure, which is a DIFFERENT outcome from a drift."""
    manifest = json.loads(json.dumps(manifest or BASE_MANIFEST))
    # These cases exercise the LANE model, not the schema-3 DOMAIN contract, and
    # every fixture builds its own instrument set. Auto-defer any instrument the
    # case did not give a domain, so a lane assertion cannot be drowned by domain
    # findings -- the domain contract has its own cases in
    # lane-visibility-audit-test.py, where it is mutation-tested.
    if "domain_deferred" not in manifest:
        manifest["domain_deferred"] = sorted(
            n for n, d in manifest["instruments"].items() if "domain" not in d)
    with tempfile.TemporaryDirectory() as d:
        sp = os.path.join(d, "src.cpp")
        with open(sp, "w") as fh:
            fh.write(source)
        model = lva.Model(sp)
        problems, unverified, derived, _underived = lva.audit(model, manifest)
        return problems, unverified, derived, model


def sites_of(derived, name):
    return sorted(s.canon() for s in derived[name])


class LaneMap(unittest.TestCase):
    def test_lane_bounds_are_ordered_and_complete(self):
        _, _, _, model = run()
        self.assertEqual(sorted(model.lane_bounds),
                         sorted(n for n, _ in lva.LANE_ANCHORS))
        los = [model.lane_bounds[n][0] for n, _ in lva.LANE_ANCHORS]
        self.assertEqual(los, sorted(los))

    def test_missing_anchor_is_a_structural_failure_not_a_pass(self):
        broken = FIXTURE.replace("  do_instruction_jit:", "  renamed_lane:")
        with self.assertRaises(lva.AuditError):
            run(source=broken)

    def test_duplicated_anchor_is_a_structural_failure(self):
        broken = FIXTURE.replace("  do_interpret:", "  do_interpret:\n  do_interpret:")
        with self.assertRaises(lva.AuditError):
            run(source=broken)

    def test_missing_observers_guard_is_a_structural_failure(self):
        """If the gate idiom vanishes the tool must refuse, not decide that
        nothing is gated -- silently reporting 'no gating' is exactly the
        class of wrong answer this tool exists to prevent."""
        broken = FIXTURE.replace("ns_m18_block_observers_armed", "some_other_gate")
        with self.assertRaises(lva.AuditError):
            run(source=broken)


class Classification(unittest.TestCase):
    def test_clean_tree_has_no_problems(self):
        problems, unverified, _, _ = run()
        self.assertEqual(problems, [], problems)
        self.assertEqual(unverified, {}, unverified)

    def test_gated_bank_membership(self):
        _, _, derived, _ = run()
        self.assertEqual(sites_of(derived, "ns_ring_record"),
                         [("legacy-jit", (), True)])

    def test_ungated_site_between_two_guarded_banks(self):
        """The ns_progress_hwm_record shape: NOT under block_observers."""
        _, _, derived, _ = run()
        self.assertEqual(sites_of(derived, "ns_hwm_record"),
                         [("legacy-jit", (), False)])

    def test_other_builtin_expect_guard_is_not_the_observers_bank(self):
        """`if (__builtin_expect(<other predicate>, false))` is a different
        idiom.  Confusing it with the bank would mark ungated instruments
        blind and vice versa."""
        _, _, derived, _ = run()
        self.assertEqual(sites_of(derived, "ns_not_in_the_bank"),
                         [("legacy-jit", (), False)])

    def test_single_statement_guard_is_tracked(self):
        _, _, derived, _ = run()
        self.assertEqual(sites_of(derived, "ns_single_guarded"),
                         [("legacy-jit", (), True)])

    def test_hosting_is_derived_transitively_from_source(self):
        """ns_systraj_record's shape: no direct call site in the dispatcher,
        reached only through a host.  The host is DERIVED, not declared."""
        problems, _, derived, _ = run()
        self.assertEqual(problems, [], problems)
        self.assertEqual(sites_of(derived, "ns_hosted"),
                         [("legacy-jit", ("ns_single_guarded",), True)])

    def test_gating_is_inherited_down_the_host_chain(self):
        """ns_hosted's own call site is ungated inside ns_single_guarded; it is
        blind anyway because its HOST is called from inside the bank."""
        _, _, derived, _ = run()
        self.assertTrue(all(s.gated for s in derived["ns_hosted"]))


class DetectsDrift(unittest.TestCase):
    """Every case here is a mutation the audit MUST catch."""

    def test_detects_wrong_hosted_by_name(self):
        """THE v1 FAILURE (ns_systraj_record -> probe68k_state): a hosted_by
        that names a real function which does NOT call the instrument.  v1
        believed the name and went green."""
        man = json.loads(json.dumps(BASE_MANIFEST))
        man["instruments"]["ns_hosted"]["hosted_by"] = ["ns_ring_record"]
        problems, _, _, _ = run(manifest=man)
        self.assertTrue(any("ns_hosted" in p and "hosted_by" in p
                            and "ns_single_guarded" in p for p in problems), problems)

    def test_detects_instrument_that_lost_its_postpublish_lane(self):
        """#3: an instrument documented as surviving the publish, that does not."""
        broken = FIXTURE.replace("\tns_receipt_entry(\"isi-interp\", pc());\n", "")
        problems, _, _, _ = run(source=broken)
        self.assertTrue(any("ns_receipt_entry" in p for p in problems), problems)

    def test_detects_wrong_gate_declaration(self):
        """#1/#2: 'this instrument is always on' when it is block_observers gated."""
        man = json.loads(json.dumps(BASE_MANIFEST))
        man["instruments"]["ns_ring_record"]["block_observers_gated"] = False
        problems, _, _, _ = run(manifest=man)
        self.assertTrue(any("ns_ring_record" in p and "block_observers_gated" in p
                            for p in problems), problems)

    def test_detects_dead_declaration(self):
        man = json.loads(json.dumps(BASE_MANIFEST))
        man["instruments"]["ns_gone"] = {"lanes": ["interp"], "sites": [
            site("interp", False)], "block_observers_gated": False}
        problems, _, _, _ = run(manifest=man)
        self.assertTrue(any("ns_gone" in p for p in problems), problems)

    def test_dead_declaration_is_reported_as_unverified_not_as_zero(self):
        man = json.loads(json.dumps(BASE_MANIFEST))
        man["instruments"]["ns_gone"] = {"lanes": [], "sites": [],
                                         "block_observers_gated": None}
        _, unverified, _, _ = run(manifest=man)
        self.assertIn("ns_gone", unverified)
        self.assertIn("no call site", unverified["ns_gone"][0])

    def test_detects_new_undeclared_instrument(self):
        broken = FIXTURE.replace("\tns_store_observe(pc());\n	}",
                                 "\tns_store_observe(pc());\n\t\tns_brand_new_probe(pc());\n	}")
        problems, _, _, _ = run(source=broken)
        self.assertTrue(any("ns_brand_new_probe" in p and "NONE of" in p
                            for p in problems), problems)

    def test_detects_lost_lane_precondition(self):
        """The NS_M18_REACH shape: the interp site escapes its arming guard."""
        broken = FIXTURE.replace("	if (other_scope) {\n\t\tns_reach_record(gpr(24));\n	}",
                                 "\tns_reach_record(gpr(24));")
        problems, _, _, _ = run(source=broken)
        self.assertTrue(any("ns_reach_record" in p and "precondition" in p
                            for p in problems), problems)

    def test_detects_instrument_moved_into_a_different_lane(self):
        broken = FIXTURE.replace("\t\t\tns_hwm_record(gpr(24));\n", "")
        broken = broken.replace("  do_interpret:",
                                "  do_interpret:\n\tns_hwm_record(gpr(24));")
        problems, _, _, _ = run(source=broken)
        self.assertTrue(any("ns_hwm_record" in p for p in problems), problems)

    def test_detects_stale_opt_out(self):
        man = json.loads(json.dumps(BASE_MANIFEST))
        man["not_instruments"]["ns_symbol_not_in_the_fixture"] = (
            "a plausible reason for a symbol that no longer exists at all")
        problems, _, _, _ = run(manifest=man)
        self.assertTrue(any("stale opt-out" in p for p in problems), problems)

    def test_detects_reasonless_opt_out(self):
        man = json.loads(json.dumps(BASE_MANIFEST))
        man["not_instruments"]["ns_m18_block_observers_armed"] = "gate"
        problems, _, _, _ = run(manifest=man)
        self.assertTrue(any("real reason string" in p for p in problems), problems)

    def test_detects_v1_schema(self):
        man = json.loads(json.dumps(BASE_MANIFEST))
        del man["_schema"]
        problems, _, _, _ = run(manifest=man)
        self.assertTrue(any("_schema" in p for p in problems), problems)


class RealTree(unittest.TestCase):
    """The shipped manifest must match the shipped dispatcher."""

    def _manifest(self):
        with open(lva.DEFAULT_MANIFEST) as fh:
            return json.load(fh)

    def test_shipped_manifest_is_clean(self):
        if not os.path.exists(lva.DEFAULT_SRC):
            self.skipTest("ppc-cpu.cpp not present")
        model = lva.Model(lva.DEFAULT_SRC)
        problems, _, _, _ = lva.audit(model, self._manifest())
        self.assertEqual(problems, [], "\n".join(problems))

    def test_progress_hwm_is_declared_blind_post_publish(self):
        """Regression pin for #1151 evidence item 1."""
        decl = self._manifest()["instruments"]["ns_progress_hwm_record"]
        self.assertEqual(decl["lanes"], ["legacy-jit"])

    def test_systraj_is_hosted_by_probe68k_check_not_probe68k_state(self):
        """Regression pin for the mis-declaration fixed by cedfb642f, which v1
        could not catch because it never checked that the named host calls the
        instrument."""
        decl = self._manifest()["instruments"]["ns_systraj_record"]
        self.assertEqual(decl["hosted_by"], ["probe68k_check"])
        self.assertFalse(decl["block_observers_gated"])

    def test_r24stream_has_an_ungated_surviving_interp_site(self):
        """Regression pin for the instrument v1 could not see at all.  A single
        boolean cannot express this row, which is why the schema is per-site."""
        decl = self._manifest()["instruments"]["r24stream_emit"]
        self.assertEqual(decl["block_observers_gated"], "mixed")
        self.assertIn({"lane": "interp", "via": [], "gated": False}, decl["sites"])
        self.assertIn({"lane": "legacy-jit", "via": ["r24ring_record"],
                       "gated": True}, decl["sites"])


class BacklogRatchet(unittest.TestCase):
    """The two parking buckets may shrink, never grow.

    Without this the ratchet is a gate that has never gone red, which is the
    same class of defect it was added to stop.
    """

    def _with_ceilings(self, ceilings, manifest):
        """Point check_ratchet at a throwaway ceilings file and capture its verdict."""
        fd, path = tempfile.mkstemp(suffix=".json")
        os.close(fd)
        with open(path, "w") as fh:
            json.dump(ceilings, fh)
        saved, lva.RATCHET = lva.RATCHET, path
        saved_stdout, sys.stdout = sys.stdout, io.StringIO()
        try:
            ok = lva.check_ratchet(manifest, False)
            return ok, sys.stdout.getvalue()
        finally:
            sys.stdout = saved_stdout
            lva.RATCHET = saved
            os.unlink(path)

    def test_growth_fails(self):
        ok, out = self._with_ceilings(
            {"unreviewed": 2, "domain_deferred": 1},
            {"unreviewed": ["a", "b", "c"], "domain_deferred": ["d"]})
        self.assertFalse(ok)
        self.assertIn("RATCHET FAIL unreviewed grew 2 -> 3", out)

    def test_growth_in_domain_deferred_also_fails(self):
        ok, out = self._with_ceilings(
            {"unreviewed": 2, "domain_deferred": 1},
            {"unreviewed": ["a", "b"], "domain_deferred": ["d", "e"]})
        self.assertFalse(ok)
        self.assertIn("RATCHET FAIL domain_deferred grew 1 -> 2", out)

    def test_holding_at_the_ceiling_passes(self):
        ok, out = self._with_ceilings(
            {"unreviewed": 2, "domain_deferred": 1},
            {"unreviewed": ["a", "b"], "domain_deferred": ["d"]})
        self.assertTrue(ok)
        self.assertIn("RATCHET OK unreviewed at its recorded ceiling of 2", out)

    def test_shrinking_passes_and_asks_to_be_locked_in(self):
        ok, out = self._with_ceilings(
            {"unreviewed": 2, "domain_deferred": 1},
            {"unreviewed": ["a"], "domain_deferred": ["d"]})
        self.assertTrue(ok)
        self.assertIn("shrank 2 -> 1", out)

    def test_missing_ceilings_file_is_a_failure_not_a_pass(self):
        """An unreadable baseline means the buckets are unbounded again.

        Treating that as green is exactly how a ratchet rots away unnoticed.
        """
        saved, lva.RATCHET = lva.RATCHET, os.path.join(
            tempfile.gettempdir(), "lane-visibility-ratchet-does-not-exist.json")
        saved_stdout, sys.stdout = sys.stdout, io.StringIO()
        try:
            ok = lva.check_ratchet({"unreviewed": [], "domain_deferred": []}, False)
            out = sys.stdout.getvalue()
        finally:
            sys.stdout = saved_stdout
            lva.RATCHET = saved
        self.assertFalse(ok)
        self.assertIn("RATCHET UNREADABLE", out)

    def test_shipped_ratchet_matches_the_shipped_manifest(self):
        """The committed ceilings must be the committed counts -- not looser.

        A ceiling recorded above today's count is slack the next agent can fill
        without the gate noticing.
        """
        with open(lva.DEFAULT_MANIFEST) as fh:
            manifest = json.load(fh)
        with open(lva.RATCHET) as fh:
            ceilings = json.load(fh)
        self.assertEqual(ceilings["unreviewed"],
                         len(set(manifest.get("unreviewed", []))))
        self.assertEqual(ceilings["domain_deferred"],
                         len(set(manifest.get("domain_deferred", []))))


if __name__ == "__main__":
    unittest.main(verbosity=2)
