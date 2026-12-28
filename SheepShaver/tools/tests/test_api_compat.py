"""Issue #205 Section 9 Workstream A pilot: API compatibility probe + comparator contracts.

Covers the trap-free static audit of the portable guest probe, parity between the C case
table and the host model, the separated reference/observation stores, the normalization
allowlist, the difference catalogue, and both mandatory negative controls (a 1-byte
destination/padding mutation must fail as UNEXPLAINED_DIFF; a catalogue exception whose
difference no longer reproduces must fail as STALE_EXCEPTION).
"""
from __future__ import annotations

import contextlib
import copy
import io
import itertools
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]
PROBE_DIR = TOOLS / "api-compat-probe"
STORE = TOOLS / "api-compat"
sys.path.insert(0, str(STORE))

import api_compat as ac  # noqa: E402

PID = "qd-srccopy-clipped-padded-v1"

# Anything that would make the probe binary emulator-specific: SheepStation testbench
# headers (which carry the 0xfe67 EmulOp stub), EmulOp/NativeOp names, raw 0xFExx
# 16-bit opcodes, the host low-memory signature, or inline assembly.
FORBIDDEN = (
    (re.compile(r"NS_TESTBENCH"), "NS_TESTBENCH"),
    (re.compile(r"emul_?op", re.I), "EmulOp"),
    (re.compile(r"native_?op", re.I), "NativeOp"),
    (re.compile(r"\b0x[fF][eE][0-9a-fA-F]{2}\b"), "16-bit 0xFExx EmulOp opcode"),
    (re.compile(r"testbench_(report|io)"), "SheepStation testbench header"),
    (re.compile(r"gt_host_guard|guest_tools_common|guest-tools-launcher"), "Guest Tools header"),
    (re.compile(r"\b0x286[04]\b|'SHST'|'Baah'|XLM_"), "SheepStation low-memory signature"),
    (re.compile(r"\b(__asm__|asm)\s*(volatile\s*)?\("), "inline assembly"),
    (re.compile(r"\bsheepshaver\b|\bNS_[A-Z_]+\b"), "emulator-only symbol"),
)


def trap_audit(text: str) -> list[str]:
    return [label for rx, label in FORBIDDEN if rx.search(text)]


def _quiet(fn, *a, **kw):
    with contextlib.redirect_stdout(io.StringIO()) as buf:
        rc = fn(*a, **kw)
    return rc, buf.getvalue()


class TrapFreeProbeAudit(unittest.TestCase):
    def test_probe_sources_carry_no_emulator_traps(self):
        files = sorted(p for p in PROBE_DIR.iterdir() if p.suffix in (".c", ".h", ".r", ".txt"))
        self.assertTrue(any(p.name == "api_compat_probe.c" for p in files), files)
        for path in files:
            with self.subTest(path=path.name):
                self.assertEqual(trap_audit(path.read_text()), [], path)

    def test_probe_includes_only_public_interfaces(self):
        src = (PROBE_DIR / "api_compat_probe.c").read_text()
        includes = re.findall(r'#include\s+[<"]([^>"]+)[>"]', src)
        self.assertEqual(sorted(includes), sorted(["Multiverse.h", "stdarg.h", "stddef.h", "stdint.h", "stdio.h", "string.h"]))

    def test_audit_kills_planted_traps(self):
        # Negative control for the audit itself: each planted token must be caught.
        for planted in (
            '#include "testbench_report.h"',
            "static UInt16 stub[] = {0xfe67};",
            "tb_invoke_bridge(); /* NS_TESTBENCH */",
            "if (GT_READ_LOWMEM32(0x2860) == 'SHST')",
            '__asm__ volatile("mr %0, 2" : "=r"(x));',
            "EmulOp(OP_DEBUG_STR);",
        ):
            with self.subTest(planted=planted):
                self.assertNotEqual(trap_audit(planted), [])

    def test_audit_flags_the_real_testbench_header(self):
        # Positive control on a real file: the Guest Tools testbench header the probe must
        # never include carries the 0xfe67 EmulOp stub and must be flagged.
        hdr = TOOLS / "guest-tools-launcher" / "testbench_report.h"
        self.assertIn("16-bit 0xFExx EmulOp opcode", trap_audit(hdr.read_text()))

    def test_built_binary_is_free_of_testbench_stub_when_present(self):
        bin_path = TOOLS.parent / "build" / "api-compat-probe" / "ApiCompatProbe.bin"
        if not bin_path.is_file():
            self.skipTest("UNMEASURED: probe binary not built in this checkout")
        fork = ac.macbinary_data_fork(bin_path.read_bytes())
        self.assertTrue(fork.startswith(b"Joy!peffpwpc"))
        # The Guest Tools testbench stub's tail: moveq #0,d3; 0xfe67 (EmulOp); addq.l #8,sp.
        self.assertNotIn(bytes.fromhex("7600fe67508f"), fork)

    def test_cmake_does_not_reach_guest_tools(self):
        cm = (PROBE_DIR / "CMakeLists.txt").read_text()
        self.assertNotIn("guest-tools-launcher", cm)
        self.assertNotIn("target_include_directories", cm)
        self.assertIn("NameRegistryLib", cm)


class CaseTableParity(unittest.TestCase):
    def test_c_case_table_matches_host_model(self):
        src = (PROBE_DIR / "api_compat_probe.c").read_text()
        body = src.split("static const CaseSpec kCases[] = {", 1)[1].split("};", 1)[0]
        rows = re.findall(r'\{"(\w+)",\s*([-\d,\s]+)\}', body)
        spec = ac.PROBE_SPECS[PID]
        self.assertEqual(len(rows), len(spec.cases))
        for (name, nums), case in zip(rows, spec.cases):
            v = [int(x) for x in nums.replace(" ", "").split(",") if x]
            self.assertEqual(name, case.name)
            self.assertEqual(v[0:3], [case.width, case.height, case.row_bytes])
            self.assertEqual(tuple(v[3:7]), case.clip)
            self.assertEqual(tuple(v[7:11]), case.dst)
            self.assertEqual(v[11:13], [case.src_left, case.src_top])

    def test_c_constants_match_host_model(self):
        src = (PROBE_DIR / "api_compat_probe.c").read_text()
        spec = ac.PROBE_SPECS[PID]
        self.assertIn(f'#define PROBE_ID "{PID}"', src)
        self.assertIn(f"kInputSeed = 0x{spec.input_seed:08X}u", src)
        self.assertIn(f"kSrcW = {spec.src_w},", src)
        self.assertIn(f"kSrcH = {spec.src_h},", src)
        self.assertIn(f"kTailGuard = {spec.tail_guard},", src)
        for token in ("0x7feb352du", "0x846ca68bu", "offset * 0x9Du", "^ 0xC3u"):
            self.assertIn(token, src)
        self.assertEqual(ac.mix32(0), 0)
        self.assertEqual(ac.sentinel_byte(0), 0xC3)

    def test_layout_exercises_padding_and_alignment(self):
        spec = ac.PROBE_SPECS[PID]
        mods = set()
        for case in spec.cases:
            self.assertGreater(case.row_bytes, case.width * 4, case.name)
            self.assertEqual(case.row_bytes % 2, 0, case.name)
            mods.add(case.row_bytes % 4)
            top, left, bottom, right = case.roi
            self.assertGreaterEqual((bottom - top) * (right - left), 64, "below kMinAccelPixels")
            self.assertTrue(top > 0 or left > 0, "ROI must leave a border guard")
        self.assertEqual(mods, {0, 2}, "need a multiple-of-4 and a 2-mod-4 rowBytes case")
        edges = {e % 8 for c in spec.cases for e in c.clip}
        self.assertIn(0, edges)
        self.assertTrue(edges - {0}, "need unaligned clip edges")


class CaptureIntegrity(unittest.TestCase):
    def setUp(self):
        self.cap = ac.synthesize_capture(ac.FALLBACK)

    def test_synthetic_capture_round_trips_and_is_clean(self):
        text = ac.render_probe_text(self.cap["probe"], self.cap["dumps"])
        parsed = ac.parse_probe_text(text)
        self.assertEqual(parsed["probe"], self.cap["probe"])
        self.assertEqual(parsed["dumps"], self.cap["dumps"])
        self.assertEqual(ac.check_capture(self.cap, store_profile=ac.FALLBACK), [])

    def test_dump_only_mutation_is_self_digest_mismatch(self):
        bad = ac.mutate_capture_byte(self.cap, "aligned", "roi", 5, keep_probe_digests=True)
        kinds = {f.kind for f in ac.check_capture(bad, store_profile=ac.FALLBACK)}
        self.assertIn("SELF_DIGEST_MISMATCH", kinds)
        self.assertIn("MODEL_MISMATCH", kinds)

    def test_model_mismatch_names_first_byte(self):
        bad = ac.mutate_capture_byte(self.cap, "unaligned", "padding", 2)
        found = [f for f in ac.check_capture(bad, store_profile=ac.FALLBACK) if f.kind == "MODEL_MISMATCH"]
        self.assertEqual(len(found), 1)
        self.assertFalse(found[0].advisory)
        self.assertIn("first differing byte offset=", found[0].detail)

    def test_hardware_model_mismatch_is_advisory_while_emulators_enforce(self):
        hw_bad = ac.mutate_capture_byte(ac.synthesize_capture(ac.HARDWARE), "aligned", "roi", 4)
        hw_findings = ac.check_capture(hw_bad, store_profile=ac.HARDWARE)
        self.assertEqual(len(hw_findings), 1)
        self.assertEqual(hw_findings[0].kind, "MODEL_MISMATCH")
        self.assertTrue(hw_findings[0].advisory)
        self.assertTrue(hw_findings[0].line().startswith("ADVISORY MODEL_MISMATCH profile=hardware-ppc-922"))

        # Malformed or corrupted hardware captures remain blocking errors.
        hw_corrupt = ac.mutate_capture_byte(
            ac.synthesize_capture(ac.HARDWARE), "aligned", "roi", 4, keep_probe_digests=True
        )
        blocking = [f for f in ac.check_capture(hw_corrupt, store_profile=ac.HARDWARE) if not f.advisory]
        self.assertEqual({f.kind for f in blocking}, {"SELF_DIGEST_MISMATCH"})

        # Both emulator profiles still hard-fail MODEL_MISMATCH.
        for emu_profile in (ac.FALLBACK, ac.ACCELERATED):
            with self.subTest(profile=emu_profile):
                emu_bad = ac.mutate_capture_byte(ac.synthesize_capture(emu_profile), "aligned", "roi", 4)
                emu_findings = ac.check_capture(emu_bad, store_profile=emu_profile)
                self.assertEqual(len(emu_findings), 1)
                self.assertEqual(emu_findings[0].kind, "MODEL_MISMATCH")
                self.assertFalse(emu_findings[0].advisory)
                self.assertFalse(emu_findings[0].line().startswith("ADVISORY "))

    def test_route_and_store_checks(self):
        cap = copy.deepcopy(self.cap)
        kinds = {f.kind for f in ac.check_capture(cap, store_profile=ac.ACCELERATED)}
        self.assertIn("STORE_ROUTE_MISMATCH", kinds)
        cap["probe"]["declared_route"] = ac.ACCELERATED
        kinds = {f.kind for f in ac.check_capture(cap, store_profile=ac.FALLBACK)}
        self.assertIn("ROUTE_MISMATCH", kinds)

    def test_missing_provenance_and_incomplete(self):
        cap = copy.deepcopy(self.cap)
        del cap["probe"]["vm_state"]
        cap["probe"]["probe_status"] = "started"
        kinds = {f.kind for f in ac.check_capture(cap, store_profile=ac.FALLBACK)}
        self.assertEqual(kinds, {"MISSING_PROVENANCE", "INCOMPLETE_CAPTURE"})

    def test_layout_drift_is_caught(self):
        cap = copy.deepcopy(self.cap)
        cap["probe"]["case.aligned.row_bytes"] = "320"
        kinds = {f.kind for f in ac.check_capture(cap, store_profile=ac.FALLBACK)}
        self.assertIn("LAYOUT_MISMATCH", kinds)

    def test_probe_identity_cross_check(self):
        cap = copy.deepcopy(self.cap)
        cap["host"]["probe_data_fork_sha256"] = "f" * 64
        kinds = {f.kind for f in ac.check_capture(cap, store_profile=ac.FALLBACK)}
        self.assertIn("PROBE_IDENTITY_MISMATCH", kinds)


class AllowlistAndCatalogue(unittest.TestCase):
    def test_committed_allowlist_loads(self):
        names = [e["field"] for e in ac.load_allowlist(STORE / "normalization.json")]
        self.assertIn("ticks_start", names)
        self.assertIn("case.*.dst_base_addr", names)

    def test_allowlist_refuses_protected_fields(self):
        for pattern in (
            "case.*.roi_sha256",
            "case.aligned.padding_sha256",
            "case.*.border_guard_sha256",
            "case.*.qd_error",
            "dump.*",
            "case.*",
            "*",
            "*.tail_guard_sha256",
            "probe_sha256",
            "case.*.self_padding_changed_bytes",
        ):
            with self.subTest(pattern=pattern):
                with self.assertRaises(ac.CaptureError):
                    ac.validate_allowlist([{"field": pattern, "class": "timestamp", "reason": "x"}])

    def test_allowlist_refuses_unknown_class(self):
        with self.assertRaises(ac.CaptureError):
            ac.validate_allowlist([{"field": "vm_state", "class": "environment", "reason": "x"}])

    def _entry(self, **kw):
        e = {
            "probe_id": PID,
            "profile": ac.ACCELERATED,
            "field": "case.aligned.roi_sha256",
            "baseline": ac.FALLBACK,
            "expected": "a",
            "observed": "b",
            "evidence": "run",
            "rationale": "why",
            "review_trigger": "when",
            "status": "accepted",
        }
        e.update(kw)
        return e

    def test_catalogue_schema(self):
        ac.validate_catalogue([self._entry()])
        for broken in (
            {k: v for k, v in self._entry().items() if k != "review_trigger"},
            self._entry(status="ignored"),
            self._entry(baseline=ac.ACCELERATED),
            self._entry(field="active_route"),
        ):
            with self.subTest(broken=broken):
                with self.assertRaises(ac.CaptureError):
                    ac.validate_catalogue([broken])
        with self.assertRaises(ac.CaptureError):
            ac.validate_catalogue([self._entry(), self._entry(observed="c")])
        # Same (probe_id, profile, field) with distinct baselines loads cleanly without collision,
        # while a duplicate (probe_id, profile, baseline, field) is still rejected.
        fb_entry = self._entry(
            probe_id=ac.GL_PROBE_ID,
            field="case.readpixels_rgba.pixels_sha256",
            baseline=ac.FALLBACK,
            expected="fb_hash",
            observed="acc_hash",
        )
        hw_entry = self._entry(
            probe_id=ac.GL_PROBE_ID,
            field="case.readpixels_rgba.pixels_sha256",
            baseline=ac.HARDWARE,
            expected="hw_hash",
            observed="acc_hash",
        )
        with tempfile.TemporaryDirectory(prefix="api-compat-cat-") as tmp:
            cat_path = Path(tmp) / "catalogue.json"
            cat_path.write_text(
                json.dumps({"schema": ac.CATALOGUE_SCHEMA, "entries": [fb_entry, hw_entry]})
            )
            loaded = ac.load_catalogue(cat_path)
            self.assertEqual(len(loaded), 2)
            self.assertEqual({e["baseline"] for e in loaded}, {ac.FALLBACK, ac.HARDWARE})
            cat_path.write_text(
                json.dumps(
                    {
                        "schema": ac.CATALOGUE_SCHEMA,
                        "entries": [fb_entry, hw_entry, dict(hw_entry, observed="other")],
                    }
                )
            )
            with self.assertRaises(ac.CaptureError):
                ac.load_catalogue(cat_path)
        self.assertEqual(
            [e for e in ac.load_catalogue(STORE / "catalogue.json") if e["probe_id"] == PID],
            [],
        )


class Comparator(unittest.TestCase):
    def setUp(self):
        self.allow = ac.load_allowlist(STORE / "normalization.json")
        self.base = ac.synthesize_capture(ac.FALLBACK)
        self.obs = ac.synthesize_capture(ac.ACCELERATED)

    def cmp(self, obs, catalogue=()):
        return ac.compare_captures(
            self.base,
            obs,
            baseline_profile=ac.FALLBACK,
            profile=ac.ACCELERATED,
            catalogue=list(catalogue),
            allowlist=self.allow,
        )

    def verdicts(self, c):
        return {k: v for v, k, *_ in c.fields if v != ac.MATCH}

    def test_identical_captures_match(self):
        c = self.cmp(self.obs)
        self.assertEqual(c.verdict(), "PASS")
        self.assertEqual(self.verdicts(c), {})
        self.assertNotIn("active_route", {k for _, k, *_ in c.fields})

    def test_allowlisted_volatile_fields_normalize(self):
        obs = copy.deepcopy(self.obs)
        obs["probe"]["ticks_start"] = "999999"
        obs["probe"]["case.unaligned.dst_base_addr"] = "0x01234560"
        self.assertEqual(self.cmp(obs).verdict(), "PASS")

    def test_mutant_kill_destination_pixel_byte(self):
        for case in ("aligned", "unaligned", "clip_edge"):
            with self.subTest(case=case):
                c = self.cmp(ac.mutate_capture_byte(self.obs, case, "roi", 17))
                self.assertEqual(self.verdicts(c).get(f"case.{case}.roi_sha256"), ac.UNEXPLAINED_DIFF)
                self.assertEqual(c.verdict(), "FAIL")

    def test_mutant_kill_row_padding_byte(self):
        for case in ("aligned", "unaligned", "clip_edge"):
            with self.subTest(case=case):
                c = self.cmp(ac.mutate_capture_byte(self.obs, case, "padding", 3))
                self.assertEqual(self.verdicts(c).get(f"case.{case}.padding_sha256"), ac.UNEXPLAINED_DIFF)
                self.assertEqual(c.verdict(), "FAIL")

    def test_mutant_kill_border_and_tail_guard(self):
        c = self.cmp(ac.mutate_capture_byte(self.obs, "clip_edge", "border_guard", 0))
        self.assertEqual(self.verdicts(c).get("case.clip_edge.border_guard_sha256"), ac.UNEXPLAINED_DIFF)
        c = self.cmp(ac.mutate_capture_byte(self.obs, "aligned", "tail_guard", 63))
        self.assertEqual(self.verdicts(c).get("case.aligned.tail_guard_sha256"), ac.UNEXPLAINED_DIFF)

    def test_error_code_difference_is_unexplained(self):
        obs = copy.deepcopy(self.obs)
        obs["probe"]["case.aligned.qd_error"] = "-108"
        self.assertEqual(self.verdicts(self.cmp(obs)), {"case.aligned.qd_error": ac.UNEXPLAINED_DIFF})

    def test_environment_difference_needs_catalogue(self):
        obs = copy.deepcopy(self.obs)
        obs["probe"]["vm_state"] = "off"
        self.assertEqual(self.verdicts(self.cmp(obs)), {"vm_state": ac.UNEXPLAINED_DIFF})
        entry = self._entry("vm_state", "on", "off")
        c = self.cmp(obs, [entry])
        self.assertEqual(self.verdicts(c), {"vm_state": ac.EXPLAINED_DIFF})
        self.assertEqual(c.verdict(), "PASS")
        c = self.cmp(obs, [dict(entry, status="open")])
        self.assertEqual(c.verdict(), "FAIL")

    def _entry(self, fld, expected, observed, **kw):
        e = {
            "probe_id": PID,
            "profile": ac.ACCELERATED,
            "field": fld,
            "baseline": ac.FALLBACK,
            "expected": expected,
            "observed": observed,
            "evidence": "synthetic",
            "rationale": "unit test",
            "review_trigger": "never",
            "status": "accepted",
        }
        e.update(kw)
        return e

    def test_mutant_kill_stale_exception(self):
        roi = self.base["probe"]["case.aligned.roi_sha256"]
        stale = self._entry("case.aligned.roi_sha256", roi, "0" * 64)
        c = self.cmp(self.obs, [stale])
        self.assertEqual(len(c.stale), 1)
        self.assertIn("no longer differs", c.stale[0])
        self.assertEqual(c.verdict(), "FAIL")

    def test_exception_for_a_different_difference_is_stale_and_unexplained(self):
        obs = ac.mutate_capture_byte(self.obs, "aligned", "roi", 1)
        entry = self._entry("case.aligned.roi_sha256", self.base["probe"]["case.aligned.roi_sha256"], "0" * 64)
        c = self.cmp(obs, [entry])
        self.assertEqual(self.verdicts(c)["case.aligned.roi_sha256"], ac.UNEXPLAINED_DIFF)
        self.assertEqual(len(c.stale), 1)

    def test_exception_for_absent_field_is_stale(self):
        c = self.cmp(self.obs, [self._entry("case.gone.roi_sha256", "a", "b")])
        self.assertIn("absent from both", c.stale[0])
        self.assertEqual(c.verdict(), "FAIL")

    def test_exception_scoped_by_baseline(self):
        obs = copy.deepcopy(self.obs)
        obs["probe"]["vm_state"] = "off"
        hw_entry = self._entry("vm_state", "on", "off", baseline=ac.HARDWARE)
        self.assertEqual(self.verdicts(self.cmp(obs, [hw_entry])), {"vm_state": ac.UNEXPLAINED_DIFF})


class StoresAndReport(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="api-compat-test-"))
        for name in ("normalization.json", "catalogue.json"):
            shutil.copy(STORE / name, self.tmp / name)
        for rel in ac.STORE_DIRS.values():
            (self.tmp / rel).mkdir(parents=True)
        (self.tmp / ac.STORE_DIRS[ac.HARDWARE] / "UNMEASURED").write_text("UNMEASURED\n")

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def put(self, profile, cap):
        path = self.tmp / ac.STORE_DIRS[profile] / f"{PID}.json"
        path.write_text(json.dumps(cap))
        return path

    def test_empty_stores_are_unmeasured_never_pass(self):
        r = ac.build_report(self.tmp)
        text = "\n".join(r.lines)
        self.assertIn("hardware_ppc_922=UNMEASURED", text)
        self.assertIn("guest_to_guest=UNMEASURED", text)
        self.assertNotIn("verdict=PASS", text)
        self.assertNotIn("unexplained=0", text)
        self.assertFalse(r.failing)
        self.assertFalse(r.hardware_measured)

    def test_guest_to_guest_pass_still_reports_hardware_unmeasured(self):
        self.put(ac.FALLBACK, ac.synthesize_capture(ac.FALLBACK))
        self.put(ac.ACCELERATED, ac.synthesize_capture(ac.ACCELERATED))
        r = ac.build_report(self.tmp)
        text = "\n".join(r.lines)
        self.assertEqual(r.guest_to_guest, "PASS")
        self.assertIn("VERDICT guest_to_guest=PASS hardware_ppc_922=UNMEASURED overall=INCOMPLETE", text)
        self.assertIn("COMPARE baseline=hardware-ppc-922 profile=sheepstation-accelerated verdict=UNMEASURED", text)
        rc, out = _quiet(ac.main, ["report", "--root", str(self.tmp)])
        self.assertEqual(rc, 0, out)
        rc, out = _quiet(ac.main, ["report", "--root", str(self.tmp), "--require-hardware"])
        self.assertEqual(rc, 2, out)

    def test_report_fails_loudly_on_mutation(self):
        self.put(ac.FALLBACK, ac.synthesize_capture(ac.FALLBACK))
        self.put(ac.ACCELERATED, ac.mutate_capture_byte(ac.synthesize_capture(ac.ACCELERATED), "unaligned", "padding", 0))
        rc, out = _quiet(ac.main, ["report", "--root", str(self.tmp)])
        self.assertEqual(rc, 1)
        self.assertIn("UNEXPLAINED_DIFF (qd-srccopy-clipped-padded-v1, sheepstation-accelerated, case.unaligned.padding_sha256)", out)
        self.assertIn("first_dump_diff_offset=", out)

    def test_report_fails_loudly_on_stale_catalogue(self):
        self.put(ac.FALLBACK, ac.synthesize_capture(ac.FALLBACK))
        self.put(ac.ACCELERATED, ac.synthesize_capture(ac.ACCELERATED))
        cat = json.loads((self.tmp / "catalogue.json").read_text())
        cat["entries"].append(
            {
                "probe_id": PID,
                "profile": ac.ACCELERATED,
                "field": "case.aligned.padding_sha256",
                "baseline": ac.FALLBACK,
                "expected": "x",
                "observed": "y",
                "evidence": "old run",
                "rationale": "fixed since",
                "review_trigger": "any",
                "status": "accepted",
            }
        )
        (self.tmp / "catalogue.json").write_text(json.dumps(cat))
        rc, out = _quiet(ac.main, ["report", "--root", str(self.tmp)])
        self.assertEqual(rc, 1)
        self.assertIn("STALE_EXCEPTION", out)

    def test_emulator_capture_in_hardware_store_is_contamination(self):
        cap = ac.synthesize_capture(ac.FALLBACK)
        cap["host"] = {"binary_sha256": "0" * 64}
        (self.tmp / ac.STORE_DIRS[ac.HARDWARE] / "UNMEASURED").unlink()
        self.put(ac.HARDWARE, cap)
        r = ac.build_report(self.tmp)
        text = "\n".join(r.lines)
        self.assertTrue(r.failing)
        self.assertIn("STORE_CONTAMINATED profile=hardware-ppc-922", text)
        self.assertIn("STORE_ROUTE_MISMATCH profile=hardware-ppc-922", text)
        self.assertFalse(r.hardware_measured)

    def test_attested_hardware_capture_with_marker_is_rejected(self):
        cap = ac.synthesize_capture(ac.HARDWARE)
        cap["attestation"] = {"operator": "o", "machine": "PowerMac3,1", "captured_on": "2027-01-01", "medium": "9.2.2"}
        self.put(ac.HARDWARE, cap)
        r = ac.build_report(self.tmp)
        self.assertIn("marker present beside a capture", "\n".join(r.lines))
        (self.tmp / ac.STORE_DIRS[ac.HARDWARE] / "UNMEASURED").unlink()
        self.put(ac.FALLBACK, ac.synthesize_capture(ac.FALLBACK))
        self.put(ac.ACCELERATED, ac.synthesize_capture(ac.ACCELERATED))
        r = ac.build_report(self.tmp)
        self.assertTrue(r.hardware_measured)
        self.assertFalse(r.failing, r.lines)

    def test_ingest_refuses_attestation_for_observation_and_files_clean_capture(self):
        cap = ac.synthesize_capture(ac.ACCELERATED)
        text = ac.render_probe_text(cap["probe"], cap["dumps"])
        with self.assertRaises(ac.CaptureError):
            ac.ingest(text, profile=ac.ACCELERATED, root=self.tmp, attestation={"operator": "x"})
        _, findings = ac.ingest(text, profile=ac.ACCELERATED, root=self.tmp, host={"emulator": "SheepStation"})
        self.assertEqual(findings, [])
        self.assertTrue((self.tmp / ac.STORE_DIRS[ac.ACCELERATED] / f"{PID}.json").is_file())
        _, findings = ac.ingest(text, profile=ac.FALLBACK, root=self.tmp)
        self.assertIn("STORE_ROUTE_MISMATCH", {f.kind for f in findings})
        self.assertFalse((self.tmp / ac.STORE_DIRS[ac.FALLBACK] / f"{PID}.json").exists())

    def test_hardware_model_mismatch_ingests_advisory_and_remains_reference(self):
        (self.tmp / ac.STORE_DIRS[ac.HARDWARE] / "UNMEASURED").unlink()
        hw_cap = ac.mutate_capture_byte(ac.synthesize_capture(ac.HARDWARE), "aligned", "roi", 0)
        hw_text = ac.render_probe_text(hw_cap["probe"], hw_cap["dumps"])
        att = {"operator": "o", "machine": "PowerMac3,1", "captured_on": "2027-01-01", "medium": "9.2.2"}
        _, findings = ac.ingest(hw_text, profile=ac.HARDWARE, root=self.tmp, attestation=att)
        self.assertEqual(len(findings), 1)
        self.assertTrue(findings[0].advisory)
        self.assertEqual(findings[0].kind, "MODEL_MISMATCH")
        self.assertTrue((self.tmp / ac.STORE_DIRS[ac.HARDWARE] / f"{PID}.json").is_file())

        # Emulator captures with the same MODEL_MISMATCH are still refused at ingest.
        for emu_profile in (ac.FALLBACK, ac.ACCELERATED):
            with self.subTest(refused_profile=emu_profile):
                emu_bad = ac.mutate_capture_byte(ac.synthesize_capture(emu_profile), "aligned", "roi", 0)
                emu_text = ac.render_probe_text(emu_bad["probe"], emu_bad["dumps"])
                _, emu_findings = ac.ingest(emu_text, profile=emu_profile, root=self.tmp)
                self.assertTrue(any(f.kind == "MODEL_MISMATCH" and not f.advisory for f in emu_findings))
                self.assertFalse((self.tmp / ac.STORE_DIRS[emu_profile] / f"{PID}.json").exists())

        # With clean emulator observations, hardware stays the reference: report surfaces the
        # advisory AND flags UNEXPLAINED_DIFF where emulator disagrees with hardware until catalogued.
        self.put(ac.FALLBACK, ac.synthesize_capture(ac.FALLBACK))
        self.put(ac.ACCELERATED, ac.synthesize_capture(ac.ACCELERATED))
        r = ac.build_report(self.tmp)
        text = "\n".join(r.lines)
        self.assertTrue(r.hardware_measured)
        self.assertIn("ADVISORY MODEL_MISMATCH profile=hardware-ppc-922 field=dump.aligned", text)
        self.assertIn("UNEXPLAINED_DIFF (qd-srccopy-clipped-padded-v1, sheepstation-guest-fallback, case.aligned.roi_sha256)", text)
        self.assertTrue(r.failing)

        # Explaining the hardware-vs-emulator differences in the catalogue yields overall=PASS
        # while still surfacing the advisory for review.
        fb = ac.synthesize_capture(ac.FALLBACK)
        cat_entries = []
        for emu_profile in (ac.FALLBACK, ac.ACCELERATED):
            for fld in ("case.aligned.roi_sha256", "case.aligned.self_roi_model_mismatch_bytes"):
                cat_entries.append(
                    {
                        "probe_id": PID,
                        "profile": emu_profile,
                        "field": fld,
                        "baseline": ac.HARDWARE,
                        "expected": hw_cap["probe"][fld],
                        "observed": fb["probe"][fld],
                        "evidence": "hardware reference review",
                        "rationale": "model under review against real PPC hardware",
                        "review_trigger": "analytic model update",
                        "status": "accepted",
                    }
                )
        (self.tmp / "catalogue.json").write_text(
            json.dumps({"schema": ac.CATALOGUE_SCHEMA, "entries": cat_entries})
        )
        rc, out = _quiet(ac.main, ["report", "--root", str(self.tmp), "--require-hardware"])
        self.assertEqual(rc, 0, out)
        self.assertIn("ADVISORY MODEL_MISMATCH profile=hardware-ppc-922 field=dump.aligned", out)
        self.assertIn("VERDICT guest_to_guest=PASS hardware_ppc_922=MEASURED overall=PASS", out)

    def test_all_eight_presence_combinations_and_missing_profile_mismatch_control(self):
        # Issue #246: test every subset of (hardware, fallback, accelerated) at the CLI,
        # checking both ordinary and --require-hardware strict verdicts and exit codes,
        # plus missing-profile-with-mismatch controls. Uses temporary stores only.
        att = {"operator": "o", "machine": "PowerMac3,1", "captured_on": "2027-01-01", "medium": "9.2.2"}
        hw = ac.synthesize_capture(ac.HARDWARE)
        hw["attestation"] = att
        fb = ac.synthesize_capture(ac.FALLBACK)
        acc = ac.synthesize_capture(ac.ACCELERATED)
        by_profile = {ac.HARDWARE: hw, ac.FALLBACK: fb, ac.ACCELERATED: acc}
        marker = self.tmp / ac.STORE_DIRS[ac.HARDWARE] / "UNMEASURED"

        for has_hw, has_fb, has_acc in itertools.product((False, True), repeat=3):
            with self.subTest(hw=has_hw, fb=has_fb, acc=has_acc):
                for p in ac.PROFILES:
                    (self.tmp / ac.STORE_DIRS[p] / f"{PID}.json").unlink(missing_ok=True)
                if has_hw:
                    marker.unlink(missing_ok=True)
                    self.put(ac.HARDWARE, by_profile[ac.HARDWARE])
                else:
                    marker.write_text("UNMEASURED\n")
                if has_fb:
                    self.put(ac.FALLBACK, by_profile[ac.FALLBACK])
                if has_acc:
                    self.put(ac.ACCELERATED, by_profile[ac.ACCELERATED])

                want_g2g = "PASS" if (has_fb and has_acc) else "UNMEASURED"
                want_hw = "MEASURED" if has_hw else "UNMEASURED"
                want_overall = "PASS" if (has_hw and has_fb and has_acc) else "INCOMPLETE"
                want_verdict = f"VERDICT guest_to_guest={want_g2g} hardware_ppc_922={want_hw} overall={want_overall}"
                if not has_hw:
                    want_hw_agree = "UNMEASURED"
                elif has_fb and has_acc:
                    want_hw_agree = "PASS"
                else:
                    want_hw_agree = "INCOMPLETE"
                if not has_acc:
                    want_acc_cov = "UNMEASURED"
                elif has_hw and has_fb:
                    want_acc_cov = "PASS"
                elif has_fb:
                    want_acc_cov = "GUEST_ONLY"
                elif has_hw:
                    want_acc_cov = "PARTIAL"
                else:
                    want_acc_cov = "UNMEASURED"
                missing = [
                    name
                    for name, ok in (
                        (ac.HARDWARE, has_hw),
                        (ac.FALLBACK, has_fb),
                        (ac.ACCELERATED, has_acc),
                    )
                    if not ok
                ]
                want_evidence = (
                    f"EVIDENCE hardware_agreement={want_hw_agree} "
                    f"acceleration_coverage={want_acc_cov} "
                    f"incomplete_evidence={','.join(missing) or 'none'}"
                )

                rc_ord, out_ord = _quiet(ac.main, ["report", "--root", str(self.tmp)])
                self.assertEqual(rc_ord, 0, out_ord)
                self.assertIn(want_evidence, out_ord)
                self.assertIn(want_verdict, out_ord)
                self.assertNotIn("NOT_APPLICABLE", out_ord)

                rc_strict, out_strict = _quiet(ac.main, ["report", "--root", str(self.tmp), "--require-hardware"])
                want_strict_rc = 0 if (has_hw and has_fb and has_acc) else 2
                self.assertEqual(rc_strict, want_strict_rc, out_strict)
                self.assertIn(want_evidence, out_strict)
                self.assertIn(want_verdict, out_strict)
                self.assertNotIn("NOT_APPLICABLE", out_strict)

        # Subprocess CLI spot-check on a previously false-passing subset (hardware + fallback only).
        (self.tmp / ac.STORE_DIRS[ac.ACCELERATED] / f"{PID}.json").unlink()
        proc = subprocess.run(
            [sys.executable, str(STORE / "api_compat.py"), "report", "--root", str(self.tmp), "--require-hardware"],
            capture_output=True,
            text=True,
            timeout=60,
            check=False,
        )
        self.assertEqual(proc.returncode, 2, proc.stdout + proc.stderr)
        self.assertIn("VERDICT guest_to_guest=UNMEASURED hardware_ppc_922=MEASURED overall=INCOMPLETE", proc.stdout)

        # Missing-profile plus actual mismatch control: must FAIL (exit 1) in both modes!
        # Case A: accelerated absent, hardware vs fallback disagree on vm_state.
        fb_mismatch = copy.deepcopy(fb)
        fb_mismatch["probe"]["vm_state"] = "off"
        self.put(ac.FALLBACK, fb_mismatch)
        for strict in (False, True):
            argv = ["report", "--root", str(self.tmp)] + (["--require-hardware"] if strict else [])
            rc, out = _quiet(ac.main, argv)
            self.assertEqual(rc, 1, out)
            self.assertIn("UNEXPLAINED_DIFF (qd-srccopy-clipped-padded-v1, sheepstation-guest-fallback, vm_state)", out)
            self.assertIn("overall=FAIL", out)

        # Case B: hardware absent, fallback vs accelerated disagree on padding byte.
        (self.tmp / ac.STORE_DIRS[ac.HARDWARE] / f"{PID}.json").unlink()
        marker.write_text("UNMEASURED\n")
        self.put(ac.FALLBACK, fb)
        self.put(ac.ACCELERATED, ac.mutate_capture_byte(acc, "unaligned", "padding", 1))
        for strict in (False, True):
            argv = ["report", "--root", str(self.tmp)] + (["--require-hardware"] if strict else [])
            rc, out = _quiet(ac.main, argv)
            self.assertEqual(rc, 1, out)
            self.assertIn("overall=FAIL", out)

    def test_stage_raw_runs_and_repeatability_check_before_ingestion(self):
        # §9A pre-hardware guardrail: keep raw repeats and metadata in separate run dirs
        # and verify repeatability before selecting a reference for ingestion.
        att = {"operator": "o", "machine": "PowerMac3,1", "captured_on": "2027-01-01", "medium": "9.2.2"}
        r1 = ac.mutate_capture_byte(ac.synthesize_capture(ac.HARDWARE), "aligned", "roi", 2)
        r2 = copy.deepcopy(r1)
        # Allowlisted volatile fields may differ across clean repeat runs.
        r2["probe"]["ticks_start"] = "2000"
        r2["probe"]["ticks_end"] = "2012"
        r2["probe"]["case.aligned.dst_base_addr"] = "0x21000000"

        d1 = self.tmp / "raw-repeats" / "run-01"
        d2 = self.tmp / "raw-repeats" / "run-02"
        d3 = self.tmp / "raw-repeats" / "run-03-drift"
        ac.stage_raw_run(ac.render_probe_text(r1["probe"], r1["dumps"]), run_dir=d1, profile=ac.HARDWARE, attestation=att)
        ac.stage_raw_run(ac.render_probe_text(r2["probe"], r2["dumps"]), run_dir=d2, profile=ac.HARDWARE, attestation=att)

        # Refuses overwriting an existing raw run directory.
        with self.assertRaises(ac.CaptureError):
            ac.stage_raw_run(ac.render_probe_text(r1["probe"], r1["dumps"]), run_dir=d1, profile=ac.HARDWARE, attestation=att)

        # Staging never writes into references/.
        self.assertEqual(list((self.tmp / ac.STORE_DIRS[ac.HARDWARE]).glob("*.json")), [])

        # Repeatability passes across r1 & r2 while surfacing ADVISORY MODEL_MISMATCH.
        rc, out = _quiet(
            ac.main,
            [
                "check-repeats",
                "--profile",
                ac.HARDWARE,
                "--allowlist",
                str(self.tmp / "normalization.json"),
                str(d1),
                str(d2),
            ],
        )
        self.assertEqual(rc, 0, out)
        self.assertIn("ADVISORY MODEL_MISMATCH profile=hardware-ppc-922 field=dump.aligned", out)
        self.assertIn("REPEATABLE profile=hardware-ppc-922 runs=2", out)

        # A 1-byte drift in a repeat fails repeatability loudly.
        r3 = ac.mutate_capture_byte(copy.deepcopy(r1), "unaligned", "padding", 0)
        ac.stage_raw_run(ac.render_probe_text(r3["probe"], r3["dumps"]), run_dir=d3, profile=ac.HARDWARE, attestation=att)
        rc_drift, out_drift = _quiet(
            ac.main,
            [
                "check-repeats",
                "--profile",
                ac.HARDWARE,
                "--allowlist",
                str(self.tmp / "normalization.json"),
                str(d1),
                str(d3),
            ],
        )
        self.assertEqual(rc_drift, 1, out_drift)
        self.assertIn("REPEAT_DRIFT run=1 field=case.unaligned.padding_sha256", out_drift)
        self.assertIn("REPEAT_FAILED", out_drift)

        # Single directory or duplicate path is refused.
        rc_one, out_one = _quiet(
            ac.main,
            ["check-repeats", "--profile", ac.HARDWARE, "--allowlist", str(self.tmp / "normalization.json"), str(d1)],
        )
        self.assertEqual(rc_one, 1, out_one)
        rc_dup, out_dup = _quiet(
            ac.main,
            [
                "check-repeats",
                "--profile",
                ac.HARDWARE,
                "--allowlist",
                str(self.tmp / "normalization.json"),
                str(d1),
                str(d1),
            ],
        )
        self.assertEqual(rc_dup, 1, out_dup)


class LiveRunnerContracts(unittest.TestCase):
    """Offline contracts for run_live_922.py (its e2e imports are lazy)."""

    @classmethod
    def setUpClass(cls):
        import run_live_922

        cls.live = run_live_922

    def test_routes_never_target_the_hardware_store(self):
        self.assertEqual(set(self.live.ROUTE_ARMS), {ac.FALLBACK, ac.ACCELERATED})
        self.assertNotIn(ac.HARDWARE, self.live.ROUTE_ARMS)
        self.assertEqual(self.live.ROUTE_ARMS[ac.FALLBACK], "sheepstation_off")
        self.assertEqual(self.live.ROUTE_ARMS[ac.ACCELERATED], "sheepstation_on")

    def test_route_env_differs_only_in_the_acceleration_switch(self):
        fb = self.live.route_env(ac.FALLBACK)
        acc = self.live.route_env(ac.ACCELERATED)
        self.assertEqual(fb["NS_RTC_EPOCH"], "3879103029")
        self.assertEqual(acc["NS_RTC_EPOCH"], "3879103029")
        self.assertEqual((fb["NS_SHEEPSTATION_DISPLAY"], acc["NS_SHEEPSTATION_DISPLAY"]), ("1", "1"))
        self.assertEqual((fb["NS_SHEEPSTATION_DISPLAY_ACCEL"], acc["NS_SHEEPSTATION_DISPLAY_ACCEL"]), ("off", "on"))
        diff = {k for k in set(fb) | set(acc) if fb.get(k) != acc.get(k)}
        self.assertEqual(diff, {"NS_SHEEPSTATION_DISPLAY_ACCEL"})
        self.assertNotIn("NS_GATES_SKIP_HOST_LOCK", fb)

    def test_ati_keys_match_display_baseline(self):
        src = (TOOLS.parent / "e2e" / "run_display_baseline.py").read_text()
        block = src.split("STANDARD_DISPLAY_ENV", 1)[1].split(")", 1)[0]
        self.assertEqual(set(re.findall(r'"(NS_[A-Z0-9_]+)"', block)), set(self.live._ATI_OFF))

    def test_probe_title_regex_accepts_done_and_fail_only(self):
        rx = self.live.PROBE_TITLE_RE
        line = "[APP] frontApp='ApiCompatProbe' modal=0 win=0x1a2b title='{}' ticks=123"
        self.assertEqual(rx.search(line.format("API Compat Done")).group(1), "API Compat Done")
        self.assertEqual(rx.search(line.format("API Compat Fail")).group(1), "API Compat Fail")
        self.assertIsNone(rx.search(line.format("Untitled")))

    def test_runner_pins_profile_and_store(self):
        self.assertEqual(self.live.PROFILE, "newworld-native-product-v0228")
        self.assertEqual(self.live.API_COMPAT, STORE)
        self.assertEqual(self.live.DEFAULT_PROBE_BIN.name, "ApiCompatProbe.bin")


class CommittedStores(unittest.TestCase):
    """The repository's own stores: hardware stays UNMEASURED and nothing is contaminated."""

    def test_hardware_store_is_unmeasured_placeholder(self):
        hw = STORE / ac.STORE_DIRS[ac.HARDWARE]
        self.assertTrue((hw / "UNMEASURED").is_file())
        self.assertEqual(sorted(hw.glob("*.json")), [])

    def test_committed_captures_match_the_current_probe_build(self):
        # Retro68 output is reproducible for the PEF data fork (the MacBinary header carries
        # timestamps), so a local build must hash to the probe_sha256 the guest reported.
        bin_path = TOOLS.parent / "build" / "api-compat-probe" / "ApiCompatProbe.bin"
        caps = sorted((STORE / "observations").glob(f"*/{PID}.json"))
        if not bin_path.is_file() or not caps:
            self.skipTest("UNMEASURED: probe binary or committed captures absent")
        import hashlib

        fork = hashlib.sha256(ac.macbinary_data_fork(bin_path.read_bytes())).hexdigest()
        for path in caps:
            with self.subTest(capture=path.parent.name):
                self.assertEqual(
                    ac.load_capture_file(path)["probe"]["probe_sha256"],
                    fork,
                    "probe source changed since the committed live capture; re-run api-compat/run_live_922.py",
                )

    def test_committed_captures_carry_no_host_paths(self):
        for path in sorted((STORE / "observations").glob("*/*.json")):
            with self.subTest(capture=path.parent.name):
                text = path.read_text()
                self.assertIsNone(re.search(r"/Users/|/private/|/tmp/|/home/", text))

    def test_scrub_host_paths(self):
        import run_live_922

        log = Path("/private/run/x/boot.log")
        self.assertEqual(run_live_922.scrub_host_paths(f"JIT-FASTPATH LIVE  {log}", log), "JIT-FASTPATH LIVE  boot.log")

    def test_committed_report_has_no_failures(self):
        r = ac.build_report(STORE)
        self.assertFalse(r.failing, "\n".join(r.lines))
        self.assertIn("hardware_ppc_922=UNMEASURED", "\n".join(r.lines))

    def test_mutant_kills_on_committed_live_captures(self):
        fb = STORE / ac.STORE_DIRS[ac.FALLBACK] / f"{PID}.json"
        acc = STORE / ac.STORE_DIRS[ac.ACCELERATED] / f"{PID}.json"
        if not (fb.is_file() and acc.is_file()):
            self.skipTest("UNMEASURED: no committed live captures")
        base, obs = ac.load_capture_file(fb), ac.load_capture_file(acc)
        allow = ac.load_allowlist(STORE / "normalization.json")
        cat = ac.load_catalogue(STORE / "catalogue.json")

        def run(o, c=cat):
            return ac.compare_captures(
                base, o, baseline_profile=ac.FALLBACK, profile=ac.ACCELERATED, catalogue=c, allowlist=allow
            )

        self.assertEqual(run(obs).verdict(), "PASS")
        for region, fld in (("roi", "roi_sha256"), ("padding", "padding_sha256")):
            c = run(ac.mutate_capture_byte(obs, "unaligned", region, 7))
            self.assertIn((ac.UNEXPLAINED_DIFF, f"case.unaligned.{fld}"), {(v, k) for v, k, *_ in c.fields})
        stale = {
            "probe_id": PID,
            "profile": ac.ACCELERATED,
            "field": "case.clip_edge.roi_sha256",
            "baseline": ac.FALLBACK,
            "expected": base["probe"]["case.clip_edge.roi_sha256"],
            "observed": "0" * 64,
            "evidence": "negative control",
            "rationale": "negative control",
            "review_trigger": "always",
            "status": "accepted",
        }
        self.assertEqual(run(obs, cat + [stale]).verdict(), "FAIL")


class AnchorBAdmissionAndRecoveryContracts(unittest.TestCase):
    """Offline contracts for AnchorBContractProbe and run_anchor_b_contracts_922.py."""

    @classmethod
    def setUpClass(cls):
        import run_anchor_b_contracts_922 as ab

        cls.ab = ab

    def test_admission_probe_is_clean_room_and_matches_api_compat_cases(self):
        probe_dir = TOOLS / "api-compat-admission-probe"
        for path in sorted(p for p in probe_dir.iterdir() if p.suffix in (".c", ".h", ".r", ".txt")):
            with self.subTest(path=path.name):
                self.assertEqual(trap_audit(path.read_text()), [], path)
        src = (probe_dir / "anchor_b_contract_probe.c").read_text()
        body = src.split("static const CaseSpec kCases[] = {", 1)[1].split("};", 1)[0]
        rows = re.findall(r'\{"(\w+)",\s*([-\d,\s]+)\}', body)
        spec = ac.PROBE_SPECS[PID]
        self.assertEqual(len(rows), len(spec.cases))
        for (name, nums), case in zip(rows, spec.cases):
            v = [int(x) for x in nums.replace(" ", "").split(",") if x]
            self.assertEqual(name, case.name)
            self.assertEqual(v[0:3], [case.width, case.height, case.row_bytes])
            self.assertEqual(tuple(v[3:7]), case.clip)
            self.assertEqual(tuple(v[7:11]), case.dst)
            self.assertEqual(v[11:13], [case.src_left, case.src_top])

    def test_arm_environments_and_cross_arm_parity_kill_divergences(self):
        self.assertEqual(self.ab.PROFILE, "newworld-native-product-v0228")
        self.assertEqual(self.ab.RTC_EPOCH, "3879103029")
        self.assertEqual(self.ab.arm_env("fallback_hook")["NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK"], "hook")
        self.assertEqual(self.ab.arm_env("fallback_draw")["NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK"], "draw")
        self.assertNotIn("NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK", self.ab.arm_env("accel_on_full"))
        for arm in self.ab.ARMS:
            env = self.ab.arm_env(arm)
            self.assertEqual(env["NS_RTC_EPOCH"], "3879103029")
            self.assertNotIn("NS_GATES_SKIP_HOST_LOCK", env)

        fields = {k: f"0x{i:016x}" for i, k in enumerate(self.ab.DIGEST_KEYS, start=1)}
        recs = {arm: {"fields": dict(fields)} for arm in self.ab.ARMS}
        self.ab.verify_cross_arm_parity(recs)

        # Negative control: a 1-field divergence on fallback_draw or srcXor fails loudly.
        bad = copy.deepcopy(recs)
        bad["fallback_draw"]["fields"]["unsupported.srcxor.roi_fnv"] = "0xdeadbeefdeadbeef"
        with self.assertRaises(AssertionError):
            self.ab.verify_cross_arm_parity(bad)


SOUND_PROBE_DIR = TOOLS / "api-compat-sound-probe"
SOUND_PID = ac.SOUND_PROBE_ID


class SoundProbeTrapFreeAudit(unittest.TestCase):
    """Static trap-free portability audit for ApiCompatSoundProbe."""

    def test_sound_probe_sources_carry_no_emulator_traps(self):
        files = sorted(p for p in SOUND_PROBE_DIR.iterdir() if p.suffix in (".c", ".h", ".r", ".txt"))
        self.assertTrue(any(p.name == "api_compat_sound_probe.c" for p in files), files)
        for path in files:
            with self.subTest(path=path.name):
                self.assertEqual(trap_audit(path.read_text()), [], path)

    def test_sound_probe_includes_only_public_interfaces(self):
        src = (SOUND_PROBE_DIR / "api_compat_sound_probe.c").read_text()
        includes = re.findall(r'#include\s+[<"]([^>"]+)[>"]', src)
        self.assertEqual(
            sorted(includes),
            sorted(["Multiverse.h", "stdarg.h", "stddef.h", "stdint.h", "stdio.h", "string.h"]),
        )

    def test_sound_probe_positive_control_catches_injected_trap(self):
        src = (SOUND_PROBE_DIR / "api_compat_sound_probe.c").read_text()
        self.assertEqual(trap_audit(src), [])
        for injected in (
            "\n#include \"testbench_report.h\"\n",
            "\nstatic uint16_t kTrap = 0xfe67;\n",
            "\nif (*(uint32_t *)0x2860 == 'SHST') {}\n",
        ):
            with self.subTest(injected=injected.strip()):
                self.assertNotEqual(trap_audit(src + injected), [])

    def test_sound_probe_cmake_is_clean_room(self):
        cm = (SOUND_PROBE_DIR / "CMakeLists.txt").read_text()
        self.assertNotIn("guest-tools-launcher", cm)
        self.assertNotIn("target_include_directories", cm)
        self.assertIn("NameRegistryLib", cm)
        self.assertIn("SoundLib", cm)
        self.assertIn("-Werror", cm)

    def test_built_sound_binary_is_free_of_testbench_stub_when_present(self):
        bin_path = TOOLS.parent / "build" / "api-compat-sound-probe" / "ApiCompatSoundProbe.bin"
        if not bin_path.is_file():
            self.skipTest("UNMEASURED: sound probe binary not built in this checkout")
        fork = ac.macbinary_data_fork(bin_path.read_bytes())
        self.assertTrue(fork.startswith(b"Joy!peffpwpc"))
        self.assertNotIn(bytes.fromhex("7600fe67508f"), fork)


class SoundProbeModelParity(unittest.TestCase):
    """Keep api_compat_sound_probe.c pinned parameters synchronized with api_compat.py."""

    def test_c_constants_match_sound_spec(self):
        src = (SOUND_PROBE_DIR / "api_compat_sound_probe.c").read_text()
        spec = ac.SOUND_PROBE_SPECS[SOUND_PID]
        self.assertIn(f'#define PROBE_ID "{SOUND_PID}"', src)
        self.assertIn(f"kInputSeed = 0x{spec.input_seed:08X}u", src)
        self.assertIn(f"kGuardBytes = {spec.guard_bytes},", src)
        self.assertIn(f"kDumpRowBytes = {spec.dump_row_bytes},", src)
        by_name = {b.name: b for b in spec.buffers}
        self.assertIn(f"kPcm16Frames = {by_name['pcm16_stereo'].frames},", src)
        self.assertIn(f"kPcm16Channels = {by_name['pcm16_stereo'].channels},", src)
        self.assertIn(f"kPcm8Frames = {by_name['pcm8_mono'].frames},", src)
        self.assertIn(f"kPcmFlushFrames = {by_name['pcm8_flush'].frames},", src)
        for token in (
            "extSH/22050Hz/2ch/16bit/1024f",
            "stdSH/22050Hz/1ch/8bit/1024f",
            "stdSH/22050Hz/1ch/8bit/8192f",
            "0x1001",
            "0x534E4431L",
            "0x2001",
            "0x464C5348L",
            "0x2002",
            "0x51554954L",
        ):
            self.assertIn(token, src)


class SoundCaptureIntegrityAndMutantKills(unittest.TestCase):
    """Per-capture checks, allowlist protections, and mutant kills for Sound Manager."""

    def setUp(self):
        self.allow = ac.load_allowlist(STORE / "normalization.json")
        self.base = ac.synthesize_capture(ac.FALLBACK, SOUND_PID)
        self.obs = ac.synthesize_capture(ac.ACCELERATED, SOUND_PID)

    def cmp(self, obs, catalogue=()):
        return ac.compare_captures(
            self.base,
            obs,
            baseline_profile=ac.FALLBACK,
            profile=ac.ACCELERATED,
            catalogue=list(catalogue),
            allowlist=self.allow,
        )

    def verdicts(self, c):
        return {k: v for v, k, *_ in c.fields if v != ac.MATCH}

    def test_sound_capture_round_trips_and_passes_integrity(self):
        text = ac.render_probe_text(self.base["probe"], self.base["dumps"])
        parsed = ac.parse_probe_text(text)
        self.assertEqual(parsed["probe"], self.base["probe"])
        self.assertEqual(parsed["dumps"], self.base["dumps"])
        self.assertEqual(ac.check_capture(self.base, store_profile=ac.FALLBACK), [])

    def test_allowlist_normalizes_sound_ticks_and_addresses_only(self):
        obs = copy.deepcopy(self.obs)
        obs["probe"]["ticks_start"] = "91234"
        obs["probe"]["ticks_end"] = "91400"
        obs["probe"]["case.seq_playback.elapsed_ticks"] = "142"
        obs["probe"]["case.flush_quiet.elapsed_ticks"] = "37"
        obs["probe"]["case.seq_playback.chan_addr"] = "0x0f123400"
        obs["probe"]["case.seq_playback.pcm16_addr"] = "0x0f200000"
        obs["probe"]["case.seq_playback.pcm8_addr"] = "0x0f300000"
        obs["probe"]["case.flush_quiet.chan_addr"] = "0x0f400000"
        obs["probe"]["case.flush_quiet.pcm_flush_addr"] = "0x0f500000"
        self.assertEqual(self.cmp(obs).verdict(), "PASS")

    def test_allowlist_refuses_protected_sound_fields(self):
        for pattern in (
            "case.seq_playback.callback_order",
            "case.*.callback_*",
            "case.invalid_calls.bad_synth_err",
            "case.seq_playback.dispose_err",
            "case.seq_playback.pcm16_format",
            "case.flush_quiet.pcm_format",
            "case.pcm16_stereo.post_pcm_sha256",
            "case.pcm8_mono.head_guard_sha256",
            "snd_mgr_version",
            "gestalt_sound",
            "case.seq_playback.timed_out",
            "case.seq_playback.status_busy",
        ):
            with self.subTest(pattern=pattern):
                with self.assertRaises(ac.CaptureError):
                    ac.validate_allowlist([{"field": pattern, "class": "timestamp", "reason": "x"}])

    def test_mutant_kill_callback_order_swap(self):
        obs = copy.deepcopy(self.obs)
        obs["probe"]["case.seq_playback.callback_order"] = (
            "13:0x1002:0x534e4432:1,13:0x1001:0x534e4431:1,"
            "13:0x1003:0x534e4433:1,13:0x1004:0x534e4434:1"
        )
        c = self.cmp(obs)
        self.assertEqual(c.verdict(), "FAIL")
        self.assertEqual(
            self.verdicts(c),
            {"case.seq_playback.callback_order": ac.UNEXPLAINED_DIFF},
        )
        # Integrity check also catches the swapped callback order on emulator observations.
        findings = ac.check_capture(obs, store_profile=ac.ACCELERATED)
        self.assertTrue(
            any(f.kind == "MODEL_MISMATCH" and not f.advisory and f.field == "case.seq_playback.callback_order" for f in findings)
        )

    def test_mutant_kill_flushed_callback_leak(self):
        obs = copy.deepcopy(self.obs)
        obs["probe"]["case.flush_quiet.callback_count"] = "2"
        obs["probe"]["case.flush_quiet.callback_order"] = "13:0x2001:0x464c5348:1,13:0x2002:0x51554954:1"
        c = self.cmp(obs)
        self.assertEqual(c.verdict(), "FAIL")
        self.assertEqual(self.verdicts(c)["case.flush_quiet.callback_order"], ac.UNEXPLAINED_DIFF)
        self.assertEqual(self.verdicts(c)["case.flush_quiet.callback_count"], ac.UNEXPLAINED_DIFF)

    def test_mutant_kill_oserr_flip(self):
        for field, flipped in (
            ("case.invalid_calls.unknown_info_err", "-205"),
            ("case.invalid_calls.bad_synth_err", "0"),
            ("case.seq_playback.dispose_err", "-205"),
            ("case.flush_quiet.cmd_flush_err", "-203"),
        ):
            with self.subTest(field=field):
                obs = copy.deepcopy(self.obs)
                obs["probe"][field] = flipped
                c = self.cmp(obs)
                self.assertEqual(c.verdict(), "FAIL")
                self.assertEqual(self.verdicts(c), {field: ac.UNEXPLAINED_DIFF})

    def test_mutant_kill_format_mismatch(self):
        for field, mutated in (
            ("case.seq_playback.pcm16_format", "extSH/44100Hz/2ch/16bit/1024f"),
            ("case.seq_playback.pcm8_format", "stdSH/22050Hz/2ch/8bit/1024f"),
            ("case.flush_quiet.pcm_format", "stdSH/11025Hz/1ch/8bit/8192f"),
        ):
            with self.subTest(field=field):
                obs = copy.deepcopy(self.obs)
                obs["probe"][field] = mutated
                c = self.cmp(obs)
                self.assertEqual(c.verdict(), "FAIL")
                self.assertEqual(self.verdicts(c), {field: ac.UNEXPLAINED_DIFF})
                self.assertIn("LAYOUT_MISMATCH", {f.kind for f in ac.check_capture(obs, store_profile=ac.ACCELERATED)})

    def test_mutant_kill_pcm_and_guard_corruption(self):
        for buf_name in ("pcm16_stereo", "pcm8_mono", "pcm8_flush"):
            for region, fld in (("head_guard", "head_guard_sha256"), ("pcm", "post_pcm_sha256"), ("tail_guard", "tail_guard_sha256")):
                with self.subTest(buf=buf_name, region=region):
                    mutated = ac.mutate_capture_byte(self.obs, buf_name, region, 5)
                    c = self.cmp(mutated)
                    self.assertEqual(c.verdict(), "FAIL")
                    self.assertEqual(self.verdicts(c).get(f"case.{buf_name}.{fld}"), ac.UNEXPLAINED_DIFF)

    def test_mutant_kill_stale_catalogue_exception(self):
        stale = {
            "probe_id": SOUND_PID,
            "profile": ac.ACCELERATED,
            "field": "case.invalid_calls.bad_synth_err",
            "baseline": ac.FALLBACK,
            "expected": "-50",
            "observed": "-204",
            "evidence": "old run",
            "rationale": "resolved since",
            "review_trigger": "any",
            "status": "accepted",
        }
        c = self.cmp(self.obs, [stale])
        self.assertEqual(c.verdict(), "FAIL")
        self.assertEqual(len(c.stale), 1)
        self.assertIn("no longer differs", c.stale[0])

    def test_hardware_sound_model_mismatch_is_advisory_while_emulators_enforce(self):
        hw = copy.deepcopy(ac.synthesize_capture(ac.HARDWARE, SOUND_PID))
        hw["probe"]["case.invalid_calls.bad_synth_err"] = "0"
        hw_findings = ac.check_capture(hw, store_profile=ac.HARDWARE)
        self.assertEqual(len(hw_findings), 1)
        self.assertEqual(hw_findings[0].kind, "MODEL_MISMATCH")
        self.assertTrue(hw_findings[0].advisory)

        emu = copy.deepcopy(ac.synthesize_capture(ac.FALLBACK, SOUND_PID))
        emu["probe"]["case.invalid_calls.bad_synth_err"] = "0"
        emu_findings = ac.check_capture(emu, store_profile=ac.FALLBACK)
        self.assertEqual(len(emu_findings), 1)
        self.assertEqual(emu_findings[0].kind, "MODEL_MISMATCH")
        self.assertFalse(emu_findings[0].advisory)


class SoundStoresAndRequireHardware(unittest.TestCase):
    """Strict 3-pair --require-hardware and stage-run/check-repeats for Sound Manager (temp stores only)."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="api-compat-sound-test-"))
        for name in ("normalization.json", "catalogue.json"):
            shutil.copy(STORE / name, self.tmp / name)
        for rel in ac.STORE_DIRS.values():
            (self.tmp / rel).mkdir(parents=True)
        (self.tmp / ac.STORE_DIRS[ac.HARDWARE] / "UNMEASURED").write_text("UNMEASURED\n")

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def put(self, profile, cap):
        path = self.tmp / ac.STORE_DIRS[profile] / f"{SOUND_PID}.json"
        path.write_text(json.dumps(cap))
        return path

    def test_all_eight_presence_combinations_for_sound_probe(self):
        att = {"operator": "o", "machine": "PowerMac3,1", "captured_on": "2027-01-01", "medium": "9.2.2"}
        hw = ac.synthesize_capture(ac.HARDWARE, SOUND_PID)
        hw["attestation"] = att
        fb = ac.synthesize_capture(ac.FALLBACK, SOUND_PID)
        acc = ac.synthesize_capture(ac.ACCELERATED, SOUND_PID)
        by_profile = {ac.HARDWARE: hw, ac.FALLBACK: fb, ac.ACCELERATED: acc}
        marker = self.tmp / ac.STORE_DIRS[ac.HARDWARE] / "UNMEASURED"

        for has_hw, has_fb, has_acc in itertools.product((False, True), repeat=3):
            with self.subTest(hw=has_hw, fb=has_fb, acc=has_acc):
                for p in ac.PROFILES:
                    (self.tmp / ac.STORE_DIRS[p] / f"{SOUND_PID}.json").unlink(missing_ok=True)
                if has_hw:
                    marker.unlink(missing_ok=True)
                    self.put(ac.HARDWARE, by_profile[ac.HARDWARE])
                else:
                    marker.write_text("UNMEASURED\n")
                if has_fb:
                    self.put(ac.FALLBACK, by_profile[ac.FALLBACK])
                if has_acc:
                    self.put(ac.ACCELERATED, by_profile[ac.ACCELERATED])

                want_g2g = "PASS" if (has_fb and has_acc) else ("UNMEASURED" if has_acc else "NOT_APPLICABLE")
                want_hw = "MEASURED" if has_hw else "UNMEASURED"
                want_overall = "PASS" if (has_hw and has_fb) else "INCOMPLETE"
                want_verdict = f"VERDICT guest_to_guest={want_g2g} hardware_ppc_922={want_hw} overall={want_overall}"
                if not has_hw:
                    want_hw_agree = "UNMEASURED"
                elif has_fb:
                    want_hw_agree = "PASS"
                else:
                    want_hw_agree = "INCOMPLETE"
                if not has_acc:
                    want_acc_cov = "NOT_APPLICABLE"
                elif has_hw and has_fb:
                    want_acc_cov = "PASS"
                elif has_fb:
                    want_acc_cov = "GUEST_ONLY"
                elif has_hw:
                    want_acc_cov = "PARTIAL"
                else:
                    want_acc_cov = "UNMEASURED"
                missing = [name for name, ok in ((ac.HARDWARE, has_hw), (ac.FALLBACK, has_fb)) if not ok]
                want_evidence = (
                    f"EVIDENCE hardware_agreement={want_hw_agree} "
                    f"acceleration_coverage={want_acc_cov} "
                    f"incomplete_evidence={','.join(missing) or 'none'}"
                )

                rc_ord, out_ord = _quiet(ac.main, ["report", "--root", str(self.tmp), "--probe-id", SOUND_PID])
                self.assertEqual(rc_ord, 0, out_ord)
                self.assertIn(want_evidence, out_ord)
                self.assertIn(want_verdict, out_ord)

                rc_strict, out_strict = _quiet(
                    ac.main, ["report", "--root", str(self.tmp), "--probe-id", SOUND_PID, "--require-hardware"]
                )
                want_strict_rc = 0 if (has_hw and has_fb) else 2
                self.assertEqual(rc_strict, want_strict_rc, out_strict)
                self.assertIn(want_evidence, out_strict)
                self.assertIn(want_verdict, out_strict)

        # Even on a guest-only pilot, if an optional accelerated capture IS present and
        # disagrees with hardware/fallback, it must fail loudly (exit 1), never be ignored.
        marker.unlink(missing_ok=True)
        self.put(ac.HARDWARE, hw)
        self.put(ac.FALLBACK, fb)
        acc_bad = copy.deepcopy(acc)
        acc_bad["probe"]["case.invalid_calls.unknown_info_err"] = "-205"
        self.put(ac.ACCELERATED, acc_bad)
        for strict in (False, True):
            argv = ["report", "--root", str(self.tmp), "--probe-id", SOUND_PID] + (
                ["--require-hardware"] if strict else []
            )
            rc, out = _quiet(ac.main, argv)
            self.assertEqual(rc, 1, out)
            self.assertIn("EVIDENCE hardware_agreement=FAIL acceleration_coverage=FAIL", out)
            self.assertIn("overall=FAIL", out)

    def test_sound_stage_run_and_check_repeats(self):
        r1 = ac.synthesize_capture(ac.FALLBACK, SOUND_PID)
        r2 = copy.deepcopy(r1)
        r2["probe"]["ticks_start"] = "5000"
        r2["probe"]["ticks_end"] = "5035"
        r2["probe"]["case.seq_playback.elapsed_ticks"] = "29"
        r2["probe"]["case.flush_quiet.elapsed_ticks"] = "6"
        r2["probe"]["case.seq_playback.chan_addr"] = "0x12345600"
        r2["probe"]["case.seq_playback.pcm16_addr"] = "0x12346000"

        d1 = self.tmp / "repeats" / "run-01"
        d2 = self.tmp / "repeats" / "run-02"
        d3 = self.tmp / "repeats" / "run-03-drift"
        ac.stage_raw_run(ac.render_probe_text(r1["probe"], r1["dumps"]), run_dir=d1, profile=ac.FALLBACK)
        ac.stage_raw_run(ac.render_probe_text(r2["probe"], r2["dumps"]), run_dir=d2, profile=ac.FALLBACK)

        rc, out = _quiet(
            ac.main,
            ["check-repeats", "--profile", ac.FALLBACK, "--allowlist", str(self.tmp / "normalization.json"), str(d1), str(d2)],
        )
        self.assertEqual(rc, 0, out)
        self.assertIn(f"REPEATABLE profile={ac.FALLBACK} runs=2 probe_id={SOUND_PID}", out)

        # Drift in an invalid-call OSErr must fail repeatability loudly.
        r3 = copy.deepcopy(r1)
        r3["probe"]["case.invalid_calls.unknown_info_err"] = "-205"
        ac.stage_raw_run(ac.render_probe_text(r3["probe"], r3["dumps"]), run_dir=d3, profile=ac.FALLBACK)
        rc_drift, out_drift = _quiet(
            ac.main,
            ["check-repeats", "--profile", ac.FALLBACK, "--allowlist", str(self.tmp / "normalization.json"), str(d1), str(d3)],
        )
        self.assertEqual(rc_drift, 1, out_drift)
        self.assertIn("REPEAT_DRIFT run=1 field=case.invalid_calls.unknown_info_err", out_drift)


class SoundLiveRunnerAndCommittedStore(unittest.TestCase):
    """Offline contracts for run_sound_live_922.py and committed Sound Manager store state."""

    @classmethod
    def setUpClass(cls):
        import run_sound_live_922

        cls.live = run_sound_live_922

    def test_sound_runner_targets_guest_fallback_only(self):
        self.assertEqual(self.live.ACTIVE_ROUTE, ac.FALLBACK)
        self.assertEqual(self.live.PROFILE, "newworld-native-product-v0228")
        self.assertEqual(self.live.RTC_EPOCH, "3879103029")
        env = self.live.sound_env(Path("/tmp/nonexistent.pcm"))
        self.assertEqual(env["NS_RTC_EPOCH"], "3879103029")
        self.assertEqual(env["SDL_AUDIODRIVER"], "disk")
        self.assertEqual(env["NS_AUDIO_OUT_RECEIPT"], "1")
        self.assertNotIn("NS_GATES_SKIP_HOST_LOCK", env)

    def test_sound_title_regex_accepts_done_and_fail_only(self):
        rx = self.live.PROBE_TITLE_RE
        line = "[APP] frontApp='ApiCompatSoundProbe' modal=0 win=0x1a2b title='{}' ticks=456"
        self.assertEqual(rx.search(line.format("API Sound Done")).group(1), "API Sound Done")
        self.assertEqual(rx.search(line.format("API Sound Fail")).group(1), "API Sound Fail")
        self.assertIsNone(rx.search(line.format("Untitled")))

    def test_parse_audio_out_matches_live_burst_and_exit_lines(self):
        sample_log = (
            "Using SDL/disk audio output\n"
            "Audio: 44100 Hz, 16-bit, 2 ch\n"
            "[AUDIO-OUT] burst=1 start_ms=100 end_ms=340 src_frames=3666 out_frames=3666 "
            "peak=1303 sources=native, audible=1 rate=44100 ch=2 driver=sdl3\n"
            "[AUDIO-OUT] burst=2 start_ms=900 end_ms=1100 src_frames=9972 out_frames=0 "
            "peak=0 sources=native, audible=0 rate=44100 ch=2 driver=sdl3\n"
            "[AUDIO-OUT] when=exit frames=100000 out_nonsilent=3666 peak=1303 hle_nonsilent=0 "
            "native_nonsilent=13638 suppressed=9972 bursts=2 audible_bursts=1 rate=44100 ch=2 device_open=1 driver=sdl3\n"
        )
        parsed = self.live.parse_audio_out(sample_log, Path("/nonexistent/capture.pcm"))
        self.assertEqual(parsed["driver"], "SDL/disk")
        self.assertEqual(parsed["burst_count"], 2)
        self.assertEqual(parsed["audible_bursts"], 1)
        self.assertEqual(parsed["exit_receipt"]["device_open"], "1")
        self.assertEqual(parsed["exit_receipt"]["out_nonsilent"], "3666")

    def test_mutant_kills_on_committed_sound_capture(self):
        cap_path = STORE / ac.STORE_DIRS[ac.FALLBACK] / f"{SOUND_PID}.json"
        if not cap_path.is_file():
            self.skipTest("UNMEASURED: no committed live sound capture")
        base = ac.load_capture_file(cap_path)
        obs = copy.deepcopy(base)
        obs["profile"] = ac.ACCELERATED
        obs["probe"]["active_route"] = ac.ACCELERATED
        obs["probe"]["declared_route"] = ac.ACCELERATED
        allow = ac.load_allowlist(STORE / "normalization.json")
        cat = ac.load_catalogue(STORE / "catalogue.json")

        def run(o, c=cat):
            return ac.compare_captures(
                base, o, baseline_profile=ac.FALLBACK, profile=ac.ACCELERATED, catalogue=c, allowlist=allow
            )

        self.assertEqual(run(obs).verdict(), "PASS")
        swapped = copy.deepcopy(obs)
        swapped["probe"]["case.seq_playback.callback_order"] = (
            "13:0x1002:0x534e4432:1,13:0x1001:0x534e4431:1,"
            "13:0x1003:0x534e4433:1,13:0x1004:0x534e4434:1"
        )
        self.assertEqual(
            run(swapped).verdict(),
            "FAIL",
        )
        flipped = copy.deepcopy(obs)
        flipped["probe"]["case.invalid_calls.unknown_info_err"] = "-231"
        self.assertEqual(run(flipped).verdict(), "FAIL")
        bad_fmt = copy.deepcopy(obs)
        bad_fmt["probe"]["case.seq_playback.pcm16_format"] = "extSH/44100Hz/2ch/16bit/1024f"
        self.assertEqual(run(bad_fmt).verdict(), "FAIL")
        stale = {
            "probe_id": SOUND_PID,
            "profile": ac.ACCELERATED,
            "field": "case.invalid_calls.bad_synth_err",
            "baseline": ac.FALLBACK,
            "expected": "-50",
            "observed": "-204",
            "evidence": "negative control",
            "rationale": "negative control",
            "review_trigger": "always",
            "status": "accepted",
        }
        self.assertEqual(run(obs, cat + [stale]).verdict(), "FAIL")

    def test_committed_sound_report_marks_hardware_unmeasured_and_accel_not_applicable(self):
        self.assertFalse((STORE / ac.STORE_DIRS[ac.ACCELERATED] / f"{SOUND_PID}.json").exists())
        r = ac.build_report(STORE, probe_id=SOUND_PID)
        text = "\n".join(r.lines)
        self.assertFalse(r.failing, text)
        self.assertIn("ROUTES contract=v1 required=hardware-ppc-922,sheepstation-guest-fallback not_applicable=sheepstation-accelerated", text)
        self.assertIn("hardware_ppc_922=UNMEASURED", text)
        self.assertIn("sheepstation-accelerated=NOT_APPLICABLE", text)
        self.assertIn(
            "EVIDENCE hardware_agreement=UNMEASURED acceleration_coverage=NOT_APPLICABLE incomplete_evidence=hardware-ppc-922",
            text,
        )
        self.assertIn("overall=INCOMPLETE", text)

    def test_committed_sound_capture_matches_current_probe_build(self):
        bin_path = TOOLS.parent / "build" / "api-compat-sound-probe" / "ApiCompatSoundProbe.bin"
        cap_path = STORE / ac.STORE_DIRS[ac.FALLBACK] / f"{SOUND_PID}.json"
        if not (bin_path.is_file() and cap_path.is_file()):
            self.skipTest("UNMEASURED: sound probe binary or committed capture absent")
        import hashlib

        fork = hashlib.sha256(ac.macbinary_data_fork(bin_path.read_bytes())).hexdigest()
        self.assertEqual(
            ac.load_capture_file(cap_path)["probe"]["probe_sha256"],
            fork,
            "sound probe source changed since the committed live capture; re-run run_sound_live_922.py",
        )


def _fake_macbinary(data_fork: bytes, *, header_tag: int = 0) -> bytes:
    """Build a minimal 128-byte MacBinary wrapper for synthetic dry-run tests."""
    hdr = bytearray(128)
    hdr[0] = 0
    hdr[1] = 4
    hdr[2:6] = b"TEST"
    hdr[74] = 0
    hdr[83:87] = len(data_fork).to_bytes(4, "big")
    hdr[100] = header_tag & 0xFF
    return bytes(hdr) + data_fork


class RouteContractsAndHardwareRehearsal(unittest.TestCase):
    """Issue #279 Section 1: versioned route contracts, #246 parity, and hardware rehearsal."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="api-compat-279-"))
        for name in ("normalization.json", "catalogue.json"):
            shutil.copy(STORE / name, self.tmp / name)
        for rel in ac.STORE_DIRS.values():
            (self.tmp / rel).mkdir(parents=True)
        (self.tmp / ac.STORE_DIRS[ac.HARDWARE] / "UNMEASURED").write_text("UNMEASURED\n")

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def _put(self, profile: str, probe_id: str, cap: dict) -> Path:
        path = self.tmp / ac.STORE_DIRS[profile] / f"{probe_id}.json"
        path.write_text(json.dumps(cap))
        return path

    def test_all_five_probes_declare_versioned_route_contracts(self):
        self.assertEqual(
            set(ac.PROBE_ROUTE_CONTRACTS),
            {
                ac.QD_PROBE_ID,
                ac.GL_PROBE_ID,
                ac.SOUND_PROBE_ID,
                ac.FILEMGR_PROBE_ID,
                ac.EVENTMGR_PROBE_ID,
            },
        )
        for pid in (ac.QD_PROBE_ID, ac.GL_PROBE_ID):
            c = ac.get_route_contract(pid)
            self.assertGreaterEqual(c.contract_version, 1)
            self.assertEqual(c.required_routes, (ac.HARDWARE, ac.FALLBACK, ac.ACCELERATED))
            self.assertTrue(c.requires_acceleration)
            self.assertEqual(c.inapplicable_routes, ())
        for pid in (ac.SOUND_PROBE_ID, ac.FILEMGR_PROBE_ID, ac.EVENTMGR_PROBE_ID):
            c = ac.get_route_contract(pid)
            self.assertGreaterEqual(c.contract_version, 1)
            self.assertEqual(c.required_routes, (ac.HARDWARE, ac.FALLBACK))
            self.assertFalse(c.requires_acceleration)
            self.assertEqual(c.inapplicable_routes, (ac.ACCELERATED,))

        # Invalid contract definitions are refused loudly.
        for bad in (
            ac.RouteContract(0, (ac.HARDWARE, ac.FALLBACK), "bad version"),
            ac.RouteContract(1, (ac.HARDWARE, ac.HARDWARE), "duplicate"),
            ac.RouteContract(1, (ac.HARDWARE, ac.FALLBACK, "bogus"), "unknown"),
            ac.RouteContract(1, (ac.FALLBACK,), "missing hardware"),
            ac.RouteContract(1, (ac.HARDWARE,), "missing fallback"),
            ac.RouteContract(1, (ac.HARDWARE, ac.FALLBACK), "   "),
        ):
            with self.subTest(bad=bad):
                with self.assertRaises(ValueError):
                    ac.validate_route_contract("test-probe-v1", bad)

    def test_filemgr_and_quickdraw_matching_hw_plus_guest_then_remove_guest(self):
        # Issue #279 Section 1.2:
        # 1) Give File Manager and QuickDraw matching synthetic hardware + guest records:
        #    File Manager completes its declared comparison; QuickDraw stays INCOMPLETE without accel.
        # 2) Remove the guest record: BOTH remain INCOMPLETE.
        att = {"operator": "op-test", "machine": "PowerMac3,1", "captured_on": "2026-12-28", "medium": "9.2.2"}
        (self.tmp / ac.STORE_DIRS[ac.HARDWARE] / "UNMEASURED").unlink()

        for pid in (ac.FILEMGR_PROBE_ID, ac.QD_PROBE_ID):
            hw = ac.synthesize_capture(ac.HARDWARE, pid)
            hw["attestation"] = att
            self._put(ac.HARDWARE, pid, hw)
            self._put(ac.FALLBACK, pid, ac.synthesize_capture(ac.FALLBACK, pid))

        rc_fm, out_fm = _quiet(
            ac.main, ["report", "--root", str(self.tmp), "--probe-id", ac.FILEMGR_PROBE_ID, "--require-hardware"]
        )
        self.assertEqual(rc_fm, 0, out_fm)
        self.assertIn(
            "EVIDENCE hardware_agreement=PASS acceleration_coverage=NOT_APPLICABLE incomplete_evidence=none",
            out_fm,
        )
        self.assertIn("VERDICT guest_to_guest=NOT_APPLICABLE hardware_ppc_922=MEASURED overall=PASS", out_fm)

        rc_qd, out_qd = _quiet(
            ac.main, ["report", "--root", str(self.tmp), "--probe-id", ac.QD_PROBE_ID, "--require-hardware"]
        )
        self.assertEqual(rc_qd, 2, out_qd)
        self.assertIn(
            "EVIDENCE hardware_agreement=INCOMPLETE acceleration_coverage=UNMEASURED "
            "incomplete_evidence=sheepstation-accelerated",
            out_qd,
        )
        self.assertIn("VERDICT guest_to_guest=UNMEASURED hardware_ppc_922=MEASURED overall=INCOMPLETE", out_qd)
        # Missing file on a required route must NEVER be inferred as NOT_APPLICABLE.
        self.assertNotIn("NOT_APPLICABLE", out_qd)

        # Remove the guest record: BOTH must remain INCOMPLETE (exit 2 under --require-hardware).
        for pid in (ac.FILEMGR_PROBE_ID, ac.QD_PROBE_ID):
            (self.tmp / ac.STORE_DIRS[ac.FALLBACK] / f"{pid}.json").unlink()

        rc_fm2, out_fm2 = _quiet(
            ac.main, ["report", "--root", str(self.tmp), "--probe-id", ac.FILEMGR_PROBE_ID, "--require-hardware"]
        )
        self.assertEqual(rc_fm2, 2, out_fm2)
        self.assertIn(
            "EVIDENCE hardware_agreement=INCOMPLETE acceleration_coverage=NOT_APPLICABLE "
            "incomplete_evidence=sheepstation-guest-fallback",
            out_fm2,
        )
        self.assertIn("overall=INCOMPLETE", out_fm2)

        rc_qd2, out_qd2 = _quiet(
            ac.main, ["report", "--root", str(self.tmp), "--probe-id", ac.QD_PROBE_ID, "--require-hardware"]
        )
        self.assertEqual(rc_qd2, 2, out_qd2)
        self.assertIn(
            "EVIDENCE hardware_agreement=INCOMPLETE acceleration_coverage=UNMEASURED "
            "incomplete_evidence=sheepstation-guest-fallback,sheepstation-accelerated",
            out_qd2,
        )
        self.assertIn("overall=INCOMPLETE", out_qd2)

    def test_unknown_probe_fails_strict_and_ordinary_modes(self):
        for strict in (False, True):
            argv = ["report", "--root", str(self.tmp), "--probe-id", "unknown-pilot-v9"] + (
                ["--require-hardware"] if strict else []
            )
            rc, out = _quiet(ac.main, argv)
            self.assertEqual(rc, 1, out)
            self.assertIn("UNKNOWN_PROBE", out)
            self.assertIn("incomplete_evidence=unknown-probe", out)
            self.assertIn("VERDICT=FAIL", out)

    def test_hardware_session_dry_run_rehearsal_all_guards(self):
        # Synthetic dry-run ONLY (temp dirs, never touches references/hardware-ppc-922/).
        import hashlib

        data_fork = b"Joy!peffpwpcSYNTHETIC-REHEARSAL-DATA-FORK"
        fork_sha = hashlib.sha256(data_fork).hexdigest()
        bin_good = self.tmp / "bins" / "ApiCompatProbe.bin"
        bin_good.parent.mkdir(parents=True)
        bin_good.write_bytes(_fake_macbinary(data_fork, header_tag=1))
        bin_same_fork_diff_wrap = self.tmp / "bins" / "ApiCompatProbe-rewrapped.bin"
        bin_same_fork_diff_wrap.write_bytes(_fake_macbinary(data_fork, header_tag=2))
        bin_bad_fork = self.tmp / "bins" / "ApiCompatProbe-tampered.bin"
        bin_bad_fork.write_bytes(_fake_macbinary(b"Joy!peffpwpcTAMPERED-FORK", header_tag=1))

        att = {
            "operator": "rehearsal-op",
            "machine": "PowerMac3,1",
            "captured_on": "2026-12-28",
            "medium": "internal ATA HFS+ Mac OS 9.2.2 retail",
            "os_version": "0x0922",
            "rom_version": "NewWorld 9.2.2 Universal (synthetic rehearsal)",
            "vm_state": "on",
            "extensions": "count:1,sha256:" + "1" * 64,
            "drivers": {
                "display": "ATI Rage 128 Pro (synthetic)",
                "opengl": "Apple OpenGL 1.2.1 (synthetic)",
                "sound": "Sound Manager 3.6.7 (synthetic)",
                "storage": "ATA 2.0 (synthetic)",
            },
            "route": ac.HARDWARE,
        }
        att_file = self.tmp / "attestation.json"
        att_file.write_text(json.dumps(att, indent=2) + "\n")

        # Genuine hardware disagreement with the analytic srcCopy model (preserved, not dropped).
        r1 = ac.mutate_capture_byte(ac.synthesize_capture(ac.HARDWARE, ac.QD_PROBE_ID), "aligned", "roi", 0)
        r1["probe"]["probe_sha256"] = fork_sha
        r2 = copy.deepcopy(r1)
        r2["probe"]["ticks_start"] = "2000"
        r2["probe"]["ticks_end"] = "2015"
        r2["probe"]["case.aligned.dst_base_addr"] = "0x22000000"

        p1 = self.tmp / "raw-in" / "run1.txt"
        p2 = self.tmp / "raw-in" / "run2.txt"
        p1.parent.mkdir(parents=True)
        p1.write_text(ac.render_probe_text(r1["probe"], r1["dumps"]))
        p2.write_text(ac.render_probe_text(r2["probe"], r2["dumps"]))

        d1 = self.tmp / "staged" / "run-01"
        d2 = self.tmp / "staged" / "run-02"
        rc_s1, out_s1 = _quiet(
            ac.main,
            [
                "stage-run",
                "--run-dir",
                str(d1),
                "--profile",
                ac.HARDWARE,
                "--probe-output",
                str(p1),
                "--probe-bin",
                str(bin_good),
                "--attestation",
                str(att_file),
            ],
        )
        self.assertEqual(rc_s1, 0, out_s1)
        rc_s2, out_s2 = _quiet(
            ac.main,
            [
                "stage-run",
                "--run-dir",
                str(d2),
                "--profile",
                ac.HARDWARE,
                "--probe-output",
                str(p2),
                "--probe-bin",
                str(bin_good),
                "--attestation",
                str(att_file),
            ],
        )
        self.assertEqual(rc_s2, 0, out_s2)

        rc_chk, out_chk = _quiet(
            ac.main,
            [
                "check-repeats",
                "--profile",
                ac.HARDWARE,
                "--allowlist",
                str(self.tmp / "normalization.json"),
                str(d1),
                str(d2),
            ],
        )
        self.assertEqual(rc_chk, 0, out_chk)
        self.assertIn("REPEAT_BINARY_MATCH", out_chk)
        self.assertIn("ADVISORY MODEL_MISMATCH profile=hardware-ppc-922 field=dump.aligned", out_chk)
        self.assertIn(f"REPEATABLE profile={ac.HARDWARE} runs=2 probe_id={ac.QD_PROBE_ID}", out_chk)

        # Negative control 1: tampered data fork fails PROBE_IDENTITY_MISMATCH.
        d_bad_fork = self.tmp / "staged" / "run-bad-fork"
        _quiet(
            ac.main,
            [
                "stage-run",
                "--run-dir",
                str(d_bad_fork),
                "--profile",
                ac.HARDWARE,
                "--probe-output",
                str(p2),
                "--probe-bin",
                str(bin_bad_fork),
                "--attestation",
                str(att_file),
            ],
        )
        rc_bf, out_bf = _quiet(
            ac.main,
            ["check-repeats", "--profile", ac.HARDWARE, "--allowlist", str(self.tmp / "normalization.json"), str(d1), str(d_bad_fork)],
        )
        self.assertEqual(rc_bf, 1, out_bf)
        self.assertIn("PROBE_IDENTITY_MISMATCH", out_bf)

        # Negative control 2: different MacBinary wrapper fails REPEAT_BINARY_MISMATCH.
        d_rewrap = self.tmp / "staged" / "run-rewrap"
        _quiet(
            ac.main,
            [
                "stage-run",
                "--run-dir",
                str(d_rewrap),
                "--profile",
                ac.HARDWARE,
                "--probe-output",
                str(p2),
                "--probe-bin",
                str(bin_same_fork_diff_wrap),
                "--attestation",
                str(att_file),
            ],
        )
        rc_rw, out_rw = _quiet(
            ac.main,
            ["check-repeats", "--profile", ac.HARDWARE, "--allowlist", str(self.tmp / "normalization.json"), str(d1), str(d_rewrap)],
        )
        self.assertEqual(rc_rw, 1, out_rw)
        self.assertIn("REPEAT_BINARY_MISMATCH", out_rw)

        # Negative control 3: missing --probe-bin on one repeat fails REPEAT_BINARY_MISMATCH.
        d_nobin = self.tmp / "staged" / "run-no-bin"
        _quiet(
            ac.main,
            [
                "stage-run",
                "--run-dir",
                str(d_nobin),
                "--profile",
                ac.HARDWARE,
                "--probe-output",
                str(p2),
                "--attestation",
                str(att_file),
            ],
        )
        rc_nb, out_nb = _quiet(
            ac.main,
            ["check-repeats", "--profile", ac.HARDWARE, "--allowlist", str(self.tmp / "normalization.json"), str(d1), str(d_nobin)],
        )
        self.assertEqual(rc_nb, 1, out_nb)
        self.assertIn("REPEAT_BINARY_MISMATCH", out_nb)

        # Negative control 4: driver/vm/extension drift in attestation fails REPEAT_ATTESTATION_DRIFT.
        att_drift = copy.deepcopy(att)
        att_drift["drivers"]["display"] = "ATI Radeon 7500 (different card)"
        att_drift_file = self.tmp / "attestation-drift.json"
        att_drift_file.write_text(json.dumps(att_drift, indent=2) + "\n")
        d_drv = self.tmp / "staged" / "run-driver-drift"
        _quiet(
            ac.main,
            [
                "stage-run",
                "--run-dir",
                str(d_drv),
                "--profile",
                ac.HARDWARE,
                "--probe-output",
                str(p2),
                "--probe-bin",
                str(bin_good),
                "--attestation",
                str(att_drift_file),
            ],
        )
        rc_drv, out_drv = _quiet(
            ac.main,
            ["check-repeats", "--profile", ac.HARDWARE, "--allowlist", str(self.tmp / "normalization.json"), str(d1), str(d_drv)],
        )
        self.assertEqual(rc_drv, 1, out_drv)
        self.assertIn("REPEAT_ATTESTATION_DRIFT run=1 field=drivers", out_drv)

        # Ingest run-01 into temp references/hardware-ppc-922/, preserving the genuine disagreement.
        (self.tmp / ac.STORE_DIRS[ac.HARDWARE] / "UNMEASURED").unlink()
        rc_ing, out_ing = _quiet(
            ac.main,
            [
                "ingest",
                "--root",
                str(self.tmp),
                "--profile",
                ac.HARDWARE,
                "--probe-output",
                str(d1 / ac.RAW_PROBE_FILENAME),
                "--probe-bin",
                str(bin_good),
                "--attestation",
                str(att_file),
            ],
        )
        self.assertEqual(rc_ing, 0, out_ing)
        self.assertIn("ADVISORY MODEL_MISMATCH", out_ing)
        self.assertIn("INGESTED profile=hardware-ppc-922 advisories=1", out_ing)

        # Emulator observations that match the analytic model still FAIL against the preserved hardware ref.
        for emu_profile in (ac.FALLBACK, ac.ACCELERATED):
            emu = ac.synthesize_capture(emu_profile, ac.QD_PROBE_ID)
            emu["probe"]["probe_sha256"] = fork_sha
            self._put(emu_profile, ac.QD_PROBE_ID, emu)
        rc_rep, out_rep = _quiet(
            ac.main, ["report", "--root", str(self.tmp), "--probe-id", ac.QD_PROBE_ID, "--require-hardware"]
        )
        self.assertEqual(rc_rep, 1, out_rep)
        self.assertIn("ADVISORY MODEL_MISMATCH profile=hardware-ppc-922 field=dump.aligned", out_rep)
        self.assertIn("UNEXPLAINED_DIFF (qd-srccopy-clipped-padded-v1, sheepstation-guest-fallback, case.aligned.roi_sha256)", out_rep)
        self.assertIn("EVIDENCE hardware_agreement=FAIL acceleration_coverage=FAIL incomplete_evidence=none", out_rep)
        self.assertIn("VERDICT guest_to_guest=PASS hardware_ppc_922=MEASURED overall=FAIL", out_rep)


if __name__ == "__main__":
    unittest.main()
