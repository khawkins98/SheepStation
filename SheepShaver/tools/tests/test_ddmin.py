#!/usr/bin/env python3
# test_ddmin.py -- unit tests for fleet-boot.py's ddmin recursion + same-reason
# predicate. Pure-Python, no live boots: a synthetic boot MODEL stands in for the
# emulator so the ddmin logic (construct-validity guard, parallel rounds, budget
# best-effort) is exercised deterministically.
#
# Run:  python3 SheepShaver/tools/test_ddmin.py   (or: python3 -m pytest test_ddmin.py)

import importlib.util
import os
import tempfile
import types
import unittest

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))


def _load_fleet():
    spec = importlib.util.spec_from_file_location(
        "fleet_boot", os.path.join(HERE, "diagnostics/fleet-boot.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


fb = _load_fleet()


def complete_policy(**overrides):
    policy = {tag: 1 for tag in fb.expected_resolved_tags()}
    policy.update(overrides)
    return policy


def config_fp_line(policy, profile="newworld", path68k="heavy"):
    resolved = ",".join(f"{tag}={policy[tag]}" for tag in sorted(policy))
    return (f"CONFIG-FP: gates=TRAMPOLINE resolved={resolved} engine=jit kdp=live "
            f"profile={profile} 68k={path68k} timescale=1\n")


class DefaultMatrixSelectorContract(unittest.TestCase):
    def test_light_rung_explicitly_opts_out_of_newworld_heavy_default(self):
        configs = {row["label"]: set(row["env"].split())
                   for row in fb.DEFAULT_MATRIX["configs"]}
        heavy = configs["heavy-8gate-baseline"]
        light = configs["heavy-8gate-light-contingency"]

        self.assertIn("NS_M18_HEAVY_68K=1", heavy)
        self.assertIn("NS_M18_HEAVY_68K=0", light)
        self.assertNotIn("NS_M18_HEAVY_68K=1", light)
        # The legacy LIGHT=0 spelling force-selects HEAVY and must never leak into
        # the LIGHT rung, especially in a contradictory-selector A/B.
        self.assertNotIn("NS_M18_LIGHT_68K=0", light)

    def test_slot_base_env_comes_from_wrapper_config_api(self):
        base = fb.read_slot_base_env(os.path.join(HERE, "core/ss-slot-boot.sh"))
        self.assertEqual(
            base,
            "NS_TERM_DUMP=1 NS_NW_TRAMPOLINE=1 NS_ROM_LENIENT=1 NS_TIME_SCALE=1 NS_THREAD_QOS=interactive",
        )

    def test_round_one_plan_declares_delta_semantics(self):
        plan = fb.ddmin_plan(fb.DEFAULT_MATRIX)
        self.assertEqual(
            plan["candidate_semantics"], "delta-over-slot-and-machine-defaults"
        )


# --------------------------------------------------------------------------
# Synthetic NewWorld boot model.  TRAMP and NK_SUPERVISOR are graduated selectors:
# deleting their explicit =1 tokens does NOT turn them off; NewWorld resolves both on.
# GATE_C remains default-off, so the only delta token needed to reproduce SEGV@L4 is C.
# --------------------------------------------------------------------------
TRAMP = "NS_M18_TRAMPOLINE=1"
GATE_C = "NS_M18_NRLIB_PEF_FINALIZE=1"
FULL = [TRAMP, "NS_M18_NK_SUPERVISOR=1", "NS_M18_HEAVY_68K=1", GATE_C]


def model(gates):
    g = set(gates)
    resolved = complete_policy()
    fp = config_fp_line(resolved).strip().removeprefix("CONFIG-FP: ")
    if GATE_C not in g:
        return {"ok": True, "rung": 3, "terminal_kind": "park-#101-dsCoreErr-spin",
                "segv": 0, "terminal_pc": "0x68067ed4", "boot_log": "/dev/null",
                "config_verified": True, "resolved_policy": resolved,
                "resolved_profile": "newworld", "resolved_68k": "heavy",
                "config_fp": fp}
    return {"ok": True, "rung": 4, "terminal_kind": "SEGV",
            "segv": 1, "terminal_pc": "0x6806e2c0", "boot_log": "/dev/null",
            "config_verified": True, "resolved_policy": resolved,
            "resolved_profile": "newworld", "resolved_68k": "heavy",
            "config_fp": fp}


def opts_ns(**kw):
    base = {"target_rung": 4, "target_terminal": None, "target_signature": None}
    base.update(kw)
    return types.SimpleNamespace(**base)


class SameReasonPredicate(unittest.TestCase):
    def test_rung_match_but_different_signature_is_rejected(self):
        # Reference = SEGV@L4. A park boot that also scored L4 (hypothetically) must
        # NOT count: wrong terminal_kind => not same-reason.
        ref = fb.result_signature(model(FULL))  # SEGV, L4, segv=1
        pred = fb.make_predicate(opts_ns(), ref)
        park_at_l4 = {"ok": True, "rung": 4, "terminal_kind": "park-#101-dsCoreErr-spin",
                      "segv": 0, "terminal_pc": "0x68067ed4"}
        self.assertFalse(pred(park_at_l4))

    def test_matching_signature_accepted(self):
        ref = fb.result_signature(model(FULL))
        pred = fb.make_predicate(opts_ns(), ref)
        self.assertTrue(pred(model([TRAMP, GATE_C])))  # SEGV@L4 reproduced

    def test_score_parses_resolved_policy_and_checks_requested_arm(self):
        line = config_fp_line(complete_policy(TRAMPOLINE=0))
        with tempfile.NamedTemporaryFile("w", delete=False) as log:
            log.write(line)
            path = log.name
        try:
            scored = fb.score(path, "/bin/false")
        finally:
            os.unlink(path)
        self.assertTrue(scored["config_verified"])
        self.assertEqual(scored["resolved_policy"]["TRAMPOLINE"], 0)
        self.assertEqual(
            fb.requested_policy_mismatches("NS_M18_TRAMPOLINE=0", scored), []
        )
        self.assertEqual(
            fb.requested_policy_mismatches("NS_M18_TRAMPOLINE=1", scored),
            ["NS_M18_TRAMPOLINE:requested=1,resolved=0"],
        )

    def test_score_rejects_partial_and_extra_resolved_policies(self):
        policies = [
            {"NK_SUPERVISOR": 1},
            {**complete_policy(), "NOT_A_CATALOG_TAG": 1},
        ]
        for policy in policies:
            with self.subTest(policy_size=len(policy)):
                with tempfile.NamedTemporaryFile("w", delete=False) as log:
                    log.write(config_fp_line(policy))
                    path = log.name
                try:
                    scored = fb.score(path, "/bin/false")
                finally:
                    os.unlink(path)
                self.assertFalse(scored["config_verified"])
                self.assertTrue(scored["config_mismatches"])
                self.assertTrue(
                    fb.requested_policy_mismatches("NS_M18_TRAMPOLINE=0", scored)
                )

    def test_score_requires_executable_catalog_exactly(self):
        # This count is a TRIPWIRE, not a fact about the code: expected_resolved_tags()
        # reads the live C++ k_graduated_gates[] catalog, so it tracks reality on its
        # own. Pinning the number forces a human to notice when the set of graduated
        # selectors changes -- which is the point (#403: default-on selector claims
        # must be truthful, #402 audited them). If this fails, do not just bump it:
        # diff the catalog, confirm each new gate is DELIBERATELY graduated, then
        # update the number and say what moved.
        #
        # 36 -> 38 on 2026-08-01: NS_M18_DEV_USB and NS_M18_USB_HID_MOUSE, the OHCI
        # controller and HID mouse graduated with the native USB path (#480/#489).
        # Both are intentionally default-on for the NewWorld profile.
        #
        # 38 -> 44 on 2026-09-11, six additions banked while this suite had no
        # automatic run (workflow triggers have been dispatch-only since
        # 865d8d713). Diffed against the catalog at d87488ed5, where 38 was set;
        # nothing was removed. Each is deliberately graduated:
        #   NS_JIT_MMIO_SITE_DIRECT, NS_JIT_MMIO_SITE_BINARY_SEARCH -- JIT MMIO
        #     site resolution, graduated before 4919cd5ba.
        #   NS_GDM_SPAN_ONCE, NS_MMIO_SPAN_FAST, NS_MMIO_SPAN_HULL, NS_IJIT_CACHE
        #     -- the #1151 performance chain, which machine_profile.cpp's own
        #     catalog comment pins as graduated FOUR AS ONE and forbids splitting.
        #
        # 44 -> 46 on 2026-09-26: NS_EXTFS_DISK_UNIT62, NS_LOWMEM_ZERO_CANONICAL --
        #   #1858/#1909 default-on, VM-off scope (#2071).
        # 46 -> 47 on 2026-09-28: NS_IJIT_JOIN_SCALAR -- NewWorld-default-on
        #   scalar continuation join with an explicit opt-out (#2161).
        # 47 -> 48: bounded Ps-only patterned XOR rendering has its own
        # explicit opt-out; its catalog entry and owning assertion move together.
        # 48 -> 47 (#2871 Phase C): NS_M18_LOWMEM_COHERENT retired (shared
        # lowmem in NATMEM_EMU is now unconditional).
        # 47 -> 48: NS_M18_DEV_AWACS graduated to NewWorld default-on (AWACS + DBDMA).
        self.assertEqual(len(fb.expected_resolved_tags()), 48)
        self.assertIn("RAGE128_MONO_INVERT32", fb.expected_resolved_tags())
        self.assertIn("TRAMPOLINE", fb.expected_resolved_tags())
        with tempfile.NamedTemporaryFile("w", delete=False) as log:
            log.write(config_fp_line(complete_policy(), profile="paravirtual",
                                     path68k="n/a"))
            path = log.name
        try:
            scored = fb.score(path, "/bin/false")
        finally:
            os.unlink(path)
        self.assertFalse(scored["config_verified"])
        self.assertIn("unexpected-profile=paravirtual", scored["config_mismatches"])
        self.assertTrue(
            fb.requested_policy_mismatches("NS_M18_TRAMPOLINE=1", scored)
        )

    def test_score_requires_observable_named_68k_policy_even_after_token_drop(self):
        for path68k in ("n/a", "bogus"):
            with self.subTest(path68k=path68k):
                with tempfile.NamedTemporaryFile("w", delete=False) as log:
                    log.write(config_fp_line(complete_policy(), path68k=path68k))
                    path = log.name
                try:
                    scored = fb.score(path, "/bin/false")
                finally:
                    os.unlink(path)
                self.assertFalse(scored["config_verified"])
                self.assertFalse(fb.resolved_policy_complete(scored))
                self.assertIn(f"unexpected-68k={path68k}", scored["config_mismatches"])
                self.assertTrue(fb.requested_policy_mismatches("", scored))

    def test_policy_check_uses_last_value_and_newworld_empty_semantics(self):
        scored = {"config_verified": True,
                  "resolved_policy": complete_policy(TRAMPOLINE=1),
                  "resolved_profile": "newworld", "resolved_68k": "heavy"}
        self.assertEqual(
            fb.requested_policy_mismatches(
                "NS_M18_TRAMPOLINE=0 NS_M18_TRAMPOLINE=1", scored
            ),
            [],
        )
        self.assertEqual(
            fb.requested_policy_mismatches("NS_M18_TRAMPOLINE=", scored), []
        )

    def test_heavy_legacy_force_precedence_is_not_reported_as_mismatch(self):
        scored = {"config_verified": True, "resolved_policy": complete_policy(),
                  "resolved_profile": "newworld", "resolved_68k": "heavy"}
        self.assertEqual(
            fb.requested_policy_mismatches(
                "NS_M18_HEAVY_68K=0 NS_M18_LIGHT_68K=0", scored
            ),
            [],
        )

    def test_light_only_force_heavy_is_cross_checked(self):
        scored = {"config_verified": True, "resolved_policy": complete_policy(),
                  "resolved_profile": "newworld", "resolved_68k": "light"}
        self.assertEqual(
            fb.requested_policy_mismatches("NS_M18_LIGHT_68K=0", scored),
            ["NS_M18_LIGHT_68K:requested=force-heavy,resolved=light"],
        )

    def test_bare_rung_without_same_reason_key_refuses(self):
        # No reference, no explicit signature/terminal => construct-validity guard
        # refuses to pass (a rung-only target is unsafe).
        pred = fb.make_predicate(opts_ns(target_rung=4), reference_sig=None)
        self.assertFalse(pred({"ok": True, "rung": 4, "terminal_kind": "SEGV", "segv": 1}))

    def test_target_terminal_pins_exact_fault_pc(self):
        # Two DIFFERENT SEGVs share terminal_kind="SEGV"; --target-terminal distinguishes
        # them by fault PC so a different-PC crash at the same rung is rejected.
        opts = opts_ns(target_rung=4, target_terminal="6806e2e0")
        pred = fb.make_predicate(opts, reference_sig=None)
        self.assertTrue(pred({"ok": True, "rung": 4, "terminal_kind": "SEGV",
                              "segv": 1, "terminal_pc": "0x6806e2e0"}))
        self.assertFalse(pred({"ok": True, "rung": 4, "terminal_kind": "SEGV",
                               "segv": 1, "terminal_pc": "0x20000000"}))


class DdminRecursion(unittest.TestCase):
    def _run(self, max_boots=64):
        self.batch_sizes = []

        def boot_many(gate_lists):
            self.batch_sizes.append(len(gate_lists))
            return [model(g) for g in gate_lists]

        factory = lambda ref: fb.make_predicate(opts_ns(), ref)
        return fb.ddmin_recurse(FULL, boot_many, factory, max_boots, verbose=False)

    def test_converges_to_load_bearing_set(self):
        minimal, trace, boots, note, ref, converged = self._run()
        self.assertTrue(converged)
        self.assertEqual(note, "converged")
        # TRAMP remains resolved on when its redundant explicit token is removed.
        self.assertEqual(set(minimal), {GATE_C})
        # The reference signature is the SEGV terminal, not merely a rung.
        self.assertEqual(ref["terminal_kind"], "SEGV")
        self.assertTrue(ref["segv"])
        # A round batched >1 candidate in parallel at least once (perf property).
        self.assertTrue(any(sz > 1 for sz in self.batch_sizes),
                        f"expected a parallel batch; sizes={self.batch_sizes}")

    def test_default_on_token_is_dropped_without_claiming_selector_is_off(self):
        minimal, *_ = self._run()
        self.assertNotIn(TRAMP, minimal)
        self.assertIn(GATE_C, minimal)

    def test_budget_exhaustion_is_unverified_not_minimal(self):
        minimal, trace, boots, note, ref, converged = self._run(max_boots=2)
        self.assertFalse(converged)
        self.assertIn("best-effort", note)
        self.assertLessEqual(boots, 2)
        # The best-effort set must itself be a VALIDATED reaching subset (here: the
        # full set, the only one proven to reach before the budget ran out).
        self.assertIn(GATE_C, minimal)

    def test_missing_resolved_fingerprint_is_not_evidence(self):
        def unverified_many(gate_lists):
            rows = []
            for gates in gate_lists:
                row = model(gates).copy()
                row["config_verified"] = False
                rows.append(row)
            return rows

        factory = lambda ref: fb.make_predicate(opts_ns(), ref)
        minimal, trace, boots, note, ref, converged = fb.ddmin_recurse(
            FULL, unverified_many, factory, 64, verbose=False
        )
        self.assertFalse(converged)
        self.assertIn("does NOT reach target", note)
        self.assertFalse(trace[0]["config_verified"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
