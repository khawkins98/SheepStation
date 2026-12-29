"""Issue #205 Section 9A OpenGL compatibility pilot tests.

Covers the trap-free static source audit and positive controls for
``ApiCompatGLProbe``, C-to-Python model parity, renderer identity isolation
(``GL_VENDOR``/``GL_RENDERER``/``GL_VERSION``/``GL_EXTENSIONS`` separated from
portable pixel & error equivalence), mutant kills (pixel digest flip,
``glGetError`` flip, stale catalogue exception), all 8 ``--require-hardware``
presence combinations in temp stores only, ``stage-run``/``check-repeats``,
live runner offline contracts, and committed store checks.
"""
from __future__ import annotations

import contextlib
import copy
import hashlib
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
PROBE_DIR = TOOLS / "api-compat-gl-probe"
STORE = TOOLS / "api-compat"
if str(STORE) not in sys.path:
    sys.path.insert(0, str(STORE))

import api_compat as ac  # noqa: E402
import gl_compat as gc  # noqa: E402

GL_PID = ac.GL_PROBE_ID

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


class GlTrapFreeProbeAudit(unittest.TestCase):
    def test_gl_probe_sources_carry_no_emulator_traps(self):
        files = sorted(p for p in PROBE_DIR.iterdir() if p.suffix in (".c", ".h", ".r", ".txt"))
        self.assertTrue(any(p.name == "api_compat_gl_probe.c" for p in files), files)
        for path in files:
            with self.subTest(path=path.name):
                self.assertEqual(trap_audit(path.read_text()), [], path)

    def test_gl_probe_includes_only_public_interfaces(self):
        src = (PROBE_DIR / "api_compat_gl_probe.c").read_text()
        includes = re.findall(r'#include\s+[<"]([^>"]+)[>"]', src)
        self.assertEqual(
            sorted(includes),
            sorted(["Multiverse.h", "stdarg.h", "stddef.h", "stdint.h", "stdio.h", "string.h"]),
        )

    def test_positive_control_catches_planted_traps_in_gl_probe(self):
        src = (PROBE_DIR / "api_compat_gl_probe.c").read_text()
        self.assertEqual(trap_audit(src), [])
        for injected in (
            '\n#include "testbench_report.h"\n',
            "\nstatic uint16_t kTrap = 0xfe67;\n",
            "\nif (*(uint32_t *)0x2860 == 'SHST') {}\n",
            '\n__asm__ volatile("mr %0, 2" : "=r"(x));\n',
            "\n/* NS_TESTBENCH */\n",
            "\nEmulOp(0);\n",
        ):
            with self.subTest(injected=injected.strip()):
                self.assertNotEqual(trap_audit(src + injected), [])

    def test_positive_control_flags_real_testbench_header(self):
        hdr = TOOLS / "guest-tools-launcher" / "testbench_report.h"
        self.assertIn("16-bit 0xFExx EmulOp opcode", trap_audit(hdr.read_text()))

    def test_gl_probe_cmake_is_clean_room(self):
        cm = (PROBE_DIR / "CMakeLists.txt").read_text()
        self.assertNotIn("guest-tools-launcher", cm)
        self.assertNotIn("target_include_directories", cm)
        self.assertIn("NameRegistryLib", cm)
        self.assertIn("-Werror", cm)

    def test_built_gl_binary_is_free_of_testbench_stub_when_present(self):
        bin_path = TOOLS.parent / "build" / "api-compat-gl-probe" / "ApiCompatGLProbe.bin"
        if not bin_path.is_file():
            self.skipTest("UNMEASURED: GL probe binary not built in this checkout")
        fork = ac.macbinary_data_fork(bin_path.read_bytes())
        self.assertTrue(fork.startswith(b"Joy!peffpwpc"))
        self.assertNotIn(bytes.fromhex("7600fe67508f"), fork)


class GlModelParity(unittest.TestCase):
    def test_c_constants_match_host_gl_spec(self):
        src = (PROBE_DIR / "api_compat_gl_probe.c").read_text()
        spec = gc.GL_PROBE_SPECS[GL_PID]
        self.assertIn(f'#define PROBE_ID "{GL_PID}"', src)
        self.assertIn(f"kInputSeed = 0x{spec.input_seed:08X}u", src)
        self.assertIn(f"kSurfW = {spec.surf_w},", src)
        self.assertIn(f"kSurfH = {spec.surf_h},", src)
        self.assertIn(f"kReadX = {spec.read_x},", src)
        self.assertIn(f"kReadY = {spec.read_y},", src)
        self.assertIn(f"kReadW = {spec.read_w},", src)
        self.assertIn(f"kReadH = {spec.read_h},", src)
        self.assertIn(f"kTailGuard = {spec.tail_guard},", src)
        for token in (
            "kGlNoError = 0x0000u",
            "kGlInvalidEnum = 0x0500u",
            "kGlInvalidValue = 0x0501u",
            "kGlBadEnumProbe = 0xDEADu",
            "offset * 0x9Du",
            "^ 0xC3u",
        ):
            self.assertIn(token, src)


class GlCaptureIntegrityAndMutantKills(unittest.TestCase):
    def setUp(self):
        self.allow = ac.load_allowlist(STORE / "normalization.json")
        self.base = ac.synthesize_capture(ac.FALLBACK, GL_PID)
        self.obs = ac.synthesize_capture(ac.ACCELERATED, GL_PID)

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

    def test_synthetic_gl_capture_round_trips_and_passes_integrity(self):
        for profile in ac.PROFILES:
            with self.subTest(profile=profile):
                cap = ac.synthesize_capture(profile, GL_PID)
                text = ac.render_probe_text(cap["probe"], cap["dumps"])
                parsed = ac.parse_probe_text(text)
                self.assertEqual(parsed["probe"], cap["probe"])
                self.assertEqual(parsed["dumps"], cap["dumps"])
                self.assertEqual(ac.check_capture(cap, store_profile=profile), [])

    def test_vendor_and_renderer_strings_are_isolated_from_portable_comparison(self):
        # Apple SW vs Hosted GL have completely different GL_VENDOR/RENDERER/VERSION/EXTENSIONS;
        # cross-profile portable equivalence must still PASS with zero portable diffs.
        self.assertNotEqual(self.base["probe"]["renderer.gl_vendor"], self.obs["probe"]["renderer.gl_vendor"])
        self.assertNotEqual(self.base["probe"]["renderer.gl_renderer"], self.obs["probe"]["renderer.gl_renderer"])
        self.assertNotEqual(self.base["probe"]["renderer.gl_version"], self.obs["probe"]["renderer.gl_version"])
        self.assertNotEqual(
            self.base["probe"]["renderer.gl_extensions"], self.obs["probe"]["renderer.gl_extensions"]
        )
        c = self.cmp(self.obs)
        self.assertEqual(c.verdict(), "PASS")
        self.assertEqual(self.verdicts(c), {})
        compared_keys = {k for _, k, *_ in c.fields}
        self.assertTrue(compared_keys.isdisjoint(gc.RENDERER_IDENTITY_FIELDS))

        # Mutating renderer identity strings even further does not perturb portable verdicts.
        obs_alt = copy.deepcopy(self.obs)
        obs_alt["probe"]["renderer.gl_renderer"] = "Other Metal Renderer v9"
        obs_alt["probe"]["renderer.gl_version"] = "1.5"
        obs_alt["probe"]["renderer.gl_extensions"] = ""
        self.assertEqual(self.cmp(obs_alt).verdict(), "PASS")

        # Catalogue refuses renderer identity fields (like axis fields).
        with self.assertRaises(ac.CaptureError):
            ac.validate_catalogue(
                [
                    {
                        "probe_id": GL_PID,
                        "profile": ac.ACCELERATED,
                        "field": "renderer.gl_vendor",
                        "baseline": ac.FALLBACK,
                        "expected": "Apple Computer, Inc.",
                        "observed": "SheepStation",
                        "evidence": "test",
                        "rationale": "test",
                        "review_trigger": "never",
                        "status": "accepted",
                    }
                ]
            )

        # Portable non-empty string invariant IS still compared and fails if broken.
        obs_empty = copy.deepcopy(self.obs)
        obs_empty["probe"]["gl_strings_nonempty"] = "0"
        c_empty = self.cmp(obs_empty)
        self.assertEqual(c_empty.verdict(), "FAIL")
        self.assertEqual(self.verdicts(c_empty), {"gl_strings_nonempty": ac.UNEXPLAINED_DIFF})

    def test_allowlist_normalizes_gl_heap_pointers_and_ticks_only(self):
        obs = copy.deepcopy(self.obs)
        obs["probe"]["ticks_start"] = "98765"
        obs["probe"]["ticks_end"] = "98800"
        obs["probe"]["offscreen_base_addr"] = "0x0e010000"
        obs["probe"]["readpixels_rgba_addr"] = "0x0e020000"
        obs["probe"]["readpixels_bgra_addr"] = "0x0e030000"
        self.assertEqual(self.cmp(obs).verdict(), "PASS")

    def test_allowlist_refuses_protected_gl_fields(self):
        for pattern in (
            "case.clear_scissor.rgb_sha256",
            "case.ortho_quads.center_rgb",
            "case.ortho_quads.quad_red_rgb",
            "case.clipped_triangles.tail_guard_sha256",
            "case.readpixels_rgba.pixels_sha256",
            "case.readpixels_rgba.center_rgba",
            "case.readpixels_rgba.changed_bytes",
            "case.gl_errors.bad_enum_err",
            "case.clear_scissor.gl_err_after",
            "gl_strings_nonempty",
            "renderer.gl_vendor",
            "renderer.*",
        ):
            with self.subTest(pattern=pattern):
                with self.assertRaises(ac.CaptureError):
                    ac.validate_allowlist([{"field": pattern, "class": "heap_pointer", "reason": "x"}])

    def test_mutant_kill_surface_pixel_digest_and_tail_guard(self):
        for case_name in ("clear_scissor", "ortho_quads", "clipped_triangles"):
            for region, fld in (("rgb", "rgb_sha256"), ("tail_guard", "tail_guard_sha256")):
                with self.subTest(case=case_name, region=region):
                    mutated = ac.mutate_capture_byte(self.obs, case_name, region, 11)
                    c = self.cmp(mutated)
                    self.assertEqual(c.verdict(), "FAIL")
                    self.assertEqual(self.verdicts(c).get(f"case.{case_name}.{fld}"), ac.UNEXPLAINED_DIFF)
                    findings = ac.check_capture(mutated, store_profile=ac.ACCELERATED)
                    self.assertTrue(any(f.kind == "MODEL_MISMATCH" and not f.advisory for f in findings))

    def test_mutant_kill_readpixels_digest_and_tail_guard(self):
        for rp_name in ("readpixels_rgba", "readpixels_bgra"):
            for region, fld in (("pixels", "pixels_sha256"), ("tail_guard", "tail_guard_sha256")):
                with self.subTest(case=rp_name, region=region):
                    mutated = ac.mutate_capture_byte(self.obs, rp_name, region, 7)
                    c = self.cmp(mutated)
                    self.assertEqual(c.verdict(), "FAIL")
                    self.assertEqual(self.verdicts(c).get(f"case.{rp_name}.{fld}"), ac.UNEXPLAINED_DIFF)
                    findings = ac.check_capture(mutated, store_profile=ac.ACCELERATED)
                    self.assertTrue(any(f.kind == "MODEL_MISMATCH" and not f.advisory for f in findings))

    def test_mutant_kill_gl_get_error_flip(self):
        for field, flipped in (
            ("case.gl_errors.valid_err", "0x0500"),
            ("case.gl_errors.bad_enum_err", "0x0000"),
            ("case.gl_errors.bad_enum_drain_err", "0x0500"),
            ("case.gl_errors.bad_viewport_err", "0x0500"),
            ("case.gl_errors.bad_scissor_err", "0x0000"),
            ("case.gl_errors.bad_gentex_err", "0x0502"),
            ("case.clear_scissor.gl_err_after", "0x0502"),
        ):
            with self.subTest(field=field):
                obs = copy.deepcopy(self.obs)
                obs["probe"][field] = flipped
                c = self.cmp(obs)
                self.assertEqual(c.verdict(), "FAIL")
                self.assertEqual(self.verdicts(c), {field: ac.UNEXPLAINED_DIFF})
                findings = ac.check_capture(obs, store_profile=ac.ACCELERATED)
                self.assertTrue(any(f.kind == "MODEL_MISMATCH" and not f.advisory for f in findings))

    def test_mutant_kill_stale_catalogue_exception(self):
        stale = {
            "probe_id": GL_PID,
            "profile": ac.ACCELERATED,
            "field": "case.clear_scissor.rgb_sha256",
            "baseline": ac.FALLBACK,
            "expected": self.base["probe"]["case.clear_scissor.rgb_sha256"],
            "observed": "0" * 64,
            "evidence": "old run",
            "rationale": "fixed since",
            "review_trigger": "any",
            "status": "accepted",
        }
        c = self.cmp(self.obs, [stale])
        self.assertEqual(c.verdict(), "FAIL")
        self.assertEqual(len(c.stale), 1)
        self.assertIn("no longer differs", c.stale[0])

    def test_unhandled_readpixels_catalogue_lifecycle(self):
        # Hosted OpenGL currently omits F_glReadPixels from opengl_spike.cpp's dispatch
        # allowlist, leaving the sentinel buffer intact. Per-capture integrity accepts
        # the intact sentinel on accelerated (while still rejecting any corrupted buffer),
        # comparison fails UNEXPLAINED_DIFF until catalogued, PASSes once explained, and
        # fails STALE_EXCEPTION when F_glReadPixels is later implemented.
        spec = gc.GL_PROBE_SPECS[GL_PID]
        unhandled = gc.synthesize_gl_capture(
            ac.ACCELERATED,
            spec,
            capture_schema=ac.CAPTURE_SCHEMA,
            probe_schema=ac.PROBE_SCHEMA,
            unhandled_readpixels=True,
        )
        self.assertEqual(ac.check_capture(unhandled, store_profile=ac.ACCELERATED), [])

        # Corrupted sentinel payload on accelerated still hard-fails MODEL_MISMATCH.
        corrupt = ac.mutate_capture_byte(unhandled, "readpixels_rgba", "pixels", 3)
        self.assertTrue(
            any(f.kind == "MODEL_MISMATCH" and not f.advisory for f in ac.check_capture(corrupt, store_profile=ac.ACCELERATED))
        )

        # Uncatalogued unhandled readpixels fails comparison as UNEXPLAINED_DIFF.
        c_uncat = self.cmp(unhandled)
        self.assertEqual(c_uncat.verdict(), "FAIL")
        diffs = self.verdicts(c_uncat)
        self.assertEqual(diffs["case.readpixels_rgba.pixels_sha256"], ac.UNEXPLAINED_DIFF)
        self.assertEqual(diffs["case.readpixels_bgra.pixels_sha256"], ac.UNEXPLAINED_DIFF)

        # Explaining all differing readpixels fields makes comparison PASS (EXPLAINED_DIFF).
        cat_entries = [
            {
                "probe_id": GL_PID,
                "profile": ac.ACCELERATED,
                "field": fld,
                "baseline": ac.FALLBACK,
                "expected": self.base["probe"][fld],
                "observed": unhandled["probe"][fld],
                "evidence": "opengl_spike.cpp dispatch allowlist",
                "rationale": "F_glReadPixels omitted while guest memory ABI is unported",
                "review_trigger": "when F_glReadPixels is ported in opengl_spike.cpp",
                "status": "accepted",
            }
            for fld in sorted(diffs)
        ]
        c_cat = self.cmp(unhandled, cat_entries)
        self.assertEqual(c_cat.verdict(), "PASS")
        self.assertEqual(c_cat.counts()[ac.EXPLAINED_DIFF], len(cat_entries))

        # Once glReadPixels matches, those catalogue entries immediately fail STALE_EXCEPTION.
        c_stale = self.cmp(self.obs, cat_entries)
        self.assertEqual(c_stale.verdict(), "FAIL")
        self.assertEqual(len(c_stale.stale), len(cat_entries))

    def test_hardware_gl_model_mismatch_is_advisory_while_emulators_enforce(self):
        hw = ac.mutate_capture_byte(ac.synthesize_capture(ac.HARDWARE, GL_PID), "clear_scissor", "rgb", 9)
        hw_findings = ac.check_capture(hw, store_profile=ac.HARDWARE)
        self.assertTrue(any(f.kind == "MODEL_MISMATCH" and f.advisory for f in hw_findings))
        self.assertFalse(any(not f.advisory for f in hw_findings))

        # Corrupt dump (SELF_DIGEST_MISMATCH) still blocks even hardware.
        hw_corrupt = ac.mutate_capture_byte(
            ac.synthesize_capture(ac.HARDWARE, GL_PID), "clear_scissor", "rgb", 9, keep_probe_digests=True
        )
        blocking = [f for f in ac.check_capture(hw_corrupt, store_profile=ac.HARDWARE) if not f.advisory]
        self.assertEqual({f.kind for f in blocking}, {"SELF_DIGEST_MISMATCH"})

        # Emulator profiles hard-fail MODEL_MISMATCH.
        for emu_profile in (ac.FALLBACK, ac.ACCELERATED):
            with self.subTest(profile=emu_profile):
                emu = ac.mutate_capture_byte(ac.synthesize_capture(emu_profile, GL_PID), "clear_scissor", "rgb", 9)
                emu_findings = ac.check_capture(emu, store_profile=emu_profile)
                self.assertTrue(any(f.kind == "MODEL_MISMATCH" and not f.advisory for f in emu_findings))


class GlStoresAndRequireHardware(unittest.TestCase):
    """Strict 3-pair --require-hardware and stage-run/check-repeats in temp stores only."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="api-compat-gl-test-"))
        shutil.copy(STORE / "normalization.json", self.tmp / "normalization.json")
        (self.tmp / "catalogue.json").write_text(
            json.dumps({"schema": ac.CATALOGUE_SCHEMA, "entries": []}) + "\n"
        )
        for rel in ac.STORE_DIRS.values():
            (self.tmp / rel).mkdir(parents=True)
        (self.tmp / ac.STORE_DIRS[ac.HARDWARE] / "UNMEASURED").write_text("UNMEASURED\n")

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def put(self, profile, cap):
        path = self.tmp / ac.STORE_DIRS[profile] / f"{GL_PID}.json"
        path.write_text(json.dumps(cap))
        return path

    def test_all_eight_presence_combinations_and_missing_profile_mismatch_control(self):
        att = {"operator": "o", "machine": "PowerMac3,1", "captured_on": "2027-01-01", "medium": "9.2.2"}
        hw = ac.synthesize_capture(ac.HARDWARE, GL_PID)
        hw["attestation"] = att
        fb = ac.synthesize_capture(ac.FALLBACK, GL_PID)
        acc = ac.synthesize_capture(ac.ACCELERATED, GL_PID)
        by_profile = {ac.HARDWARE: hw, ac.FALLBACK: fb, ac.ACCELERATED: acc}
        marker = self.tmp / ac.STORE_DIRS[ac.HARDWARE] / "UNMEASURED"

        for has_hw, has_fb, has_acc in itertools.product((False, True), repeat=3):
            with self.subTest(hw=has_hw, fb=has_fb, acc=has_acc):
                for p in ac.PROFILES:
                    (self.tmp / ac.STORE_DIRS[p] / f"{GL_PID}.json").unlink(missing_ok=True)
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

                rc_ord, out_ord = _quiet(ac.main, ["report", "--root", str(self.tmp), "--probe-id", GL_PID])
                self.assertEqual(rc_ord, 0, out_ord)
                self.assertIn(want_evidence, out_ord)
                self.assertIn(want_verdict, out_ord)
                self.assertNotIn("NOT_APPLICABLE", out_ord)

                rc_strict, out_strict = _quiet(
                    ac.main, ["report", "--root", str(self.tmp), "--probe-id", GL_PID, "--require-hardware"]
                )
                want_strict_rc = 0 if (has_hw and has_fb and has_acc) else 2
                self.assertEqual(rc_strict, want_strict_rc, out_strict)
                self.assertIn(want_evidence, out_strict)
                self.assertIn(want_verdict, out_strict)
                self.assertNotIn("NOT_APPLICABLE", out_strict)

        # Missing-profile mismatch control: hardware absent, fallback vs accelerated disagree.
        (self.tmp / ac.STORE_DIRS[ac.HARDWARE] / f"{GL_PID}.json").unlink()
        marker.write_text("UNMEASURED\n")
        self.put(ac.FALLBACK, fb)
        self.put(ac.ACCELERATED, ac.mutate_capture_byte(acc, "ortho_quads", "rgb", 5))
        for strict in (False, True):
            argv = ["report", "--root", str(self.tmp), "--probe-id", GL_PID] + (
                ["--require-hardware"] if strict else []
            )
            rc, out = _quiet(ac.main, argv)
            self.assertEqual(rc, 1, out)
            self.assertIn("overall=FAIL", out)

    def test_emulator_opengl_spike_provenance_in_hardware_store_is_contamination(self):
        cap = ac.synthesize_capture(ac.HARDWARE, GL_PID)
        cap["attestation"] = {"operator": "o", "machine": "PowerMac3,1", "captured_on": "2027-01-01", "medium": "9.2.2"}
        cap["host"] = {"opengl_spike": {"enabled": True, "summaries": []}}
        (self.tmp / ac.STORE_DIRS[ac.HARDWARE] / "UNMEASURED").unlink()
        self.put(ac.HARDWARE, cap)
        r = ac.build_report(self.tmp, probe_id=GL_PID)
        self.assertTrue(r.failing)
        self.assertIn("STORE_CONTAMINATED profile=hardware-ppc-922", "\n".join(r.lines))

    def test_gl_stage_run_and_check_repeats(self):
        r1 = ac.synthesize_capture(ac.ACCELERATED, GL_PID)
        r2 = copy.deepcopy(r1)
        r2["probe"]["ticks_start"] = "5100"
        r2["probe"]["ticks_end"] = "5119"
        r2["probe"]["offscreen_base_addr"] = "0x0f010000"
        r2["probe"]["readpixels_rgba_addr"] = "0x0f020000"
        r2["probe"]["readpixels_bgra_addr"] = "0x0f030000"

        d1 = self.tmp / "repeats" / "run-01"
        d2 = self.tmp / "repeats" / "run-02"
        d3 = self.tmp / "repeats" / "run-03-drift"
        d4 = self.tmp / "repeats" / "run-04-renderer-drift"
        ac.stage_raw_run(ac.render_probe_text(r1["probe"], r1["dumps"]), run_dir=d1, profile=ac.ACCELERATED)
        ac.stage_raw_run(ac.render_probe_text(r2["probe"], r2["dumps"]), run_dir=d2, profile=ac.ACCELERATED)

        rc, out = _quiet(
            ac.main,
            [
                "check-repeats",
                "--profile",
                ac.ACCELERATED,
                "--allowlist",
                str(self.tmp / "normalization.json"),
                str(d1),
                str(d2),
            ],
        )
        self.assertEqual(rc, 0, out)
        self.assertIn(f"REPEATABLE profile={ac.ACCELERATED} runs=2 probe_id={GL_PID}", out)

        # Pixel drift fails repeatability loudly.
        r3 = ac.mutate_capture_byte(copy.deepcopy(r1), "clipped_triangles", "rgb", 2)
        ac.stage_raw_run(ac.render_probe_text(r3["probe"], r3["dumps"]), run_dir=d3, profile=ac.ACCELERATED)
        rc_drift, out_drift = _quiet(
            ac.main,
            [
                "check-repeats",
                "--profile",
                ac.ACCELERATED,
                "--allowlist",
                str(self.tmp / "normalization.json"),
                str(d1),
                str(d3),
            ],
        )
        self.assertEqual(rc_drift, 1, out_drift)
        self.assertIn("REPEAT_FAILED", out_drift)

        # Within the same profile, renderer identity drift is also caught by check-repeats.
        r4 = copy.deepcopy(r1)
        r4["probe"]["renderer.gl_version"] = "1.2"
        ac.stage_raw_run(ac.render_probe_text(r4["probe"], r4["dumps"]), run_dir=d4, profile=ac.ACCELERATED)
        rc_rend, out_rend = _quiet(
            ac.main,
            [
                "check-repeats",
                "--profile",
                ac.ACCELERATED,
                "--allowlist",
                str(self.tmp / "normalization.json"),
                str(d1),
                str(d4),
            ],
        )
        self.assertEqual(rc_rend, 1, out_rend)
        self.assertIn("REPEAT_DRIFT run=1 field=renderer.gl_version", out_rend)


class GlLiveRunnerAndCommittedStore(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        import run_gl_live_922

        cls.live = run_gl_live_922

    def test_gl_runner_contracts(self):
        self.assertEqual(set(self.live.ROUTES), {ac.FALLBACK, ac.ACCELERATED})
        self.assertNotIn(ac.HARDWARE, self.live.ROUTES)
        self.assertEqual(self.live.PROFILE, "newworld-native-product-v0228")
        self.assertEqual(self.live.RTC_EPOCH, "3879103029")
        fb = self.live.route_env(ac.FALLBACK)
        acc = self.live.route_env(ac.ACCELERATED)
        self.assertEqual((fb["NS_OPENGL_SPIKE"], acc["NS_OPENGL_SPIKE"]), ("0", "1"))
        self.assertEqual((fb["NS_SHEEPSTATION_DISPLAY"], acc["NS_SHEEPSTATION_DISPLAY"]), ("1", "1"))
        self.assertEqual((fb["NS_SHEEPSTATION_DISPLAY_ACCEL"], acc["NS_SHEEPSTATION_DISPLAY_ACCEL"]), ("off", "off"))
        self.assertEqual((fb["NS_RTC_EPOCH"], acc["NS_RTC_EPOCH"]), ("3879103029", "3879103029"))
        self.assertNotIn("NS_GATES_SKIP_HOST_LOCK", fb)
        self.assertNotIn("NS_GATES_SKIP_HOST_LOCK", acc)

    def test_gl_title_and_summary_regexes(self):
        line = "[APP] frontApp='ApiCompatGLProbe' modal=0 win=0x1a2b title='{}' ticks=789"
        self.assertEqual(self.live.PROBE_TITLE_RE.search(line.format("API GL Done")).group(1), "API GL Done")
        self.assertEqual(self.live.PROBE_TITLE_RE.search(line.format("API GL Fail")).group(1), "API GL Fail")
        self.assertIsNone(self.live.PROBE_TITLE_RE.search(line.format("Untitled")))

        sample = "[OPENGL-SPIKE] summary swaps=3 rejected=0 swap-us=1200 readback-us=900 max-swap-us=500 timed=1\n"
        parsed = self.live.parse_opengl_spike_summary(sample)
        self.assertEqual(parsed, [{"swaps": 3, "rejected": 0, "swap_us": 1200, "readback_us": 900, "max_swap_us": 500, "timed": 1}])

    def test_dispatch_scopes_hosted_summary_but_not_apple_veto(self):
        sample = "[OPENGL-SPIKE] summary swaps=3 rejected=0 swap-us=1200 readback-us=900 max-swap-us=500 timed=1\n"
        stale = "before Open\n" + sample
        check = self.live.check_gl_route
        with self.assertRaisesRegex(RuntimeError, "expected 1 Hosted OpenGL"):
            check(stale, ac.ACCELERATED, len(stale))
        self.assertEqual(check(stale + sample, ac.ACCELERATED, len(stale)),
                         self.live.parse_opengl_spike_summary(sample))
        for offset in (0, len(stale)):
            with self.assertRaisesRegex(RuntimeError, "fallback"):
                check(stale, ac.FALLBACK, offset)
        self.assertEqual(check("before Open\n", ac.FALLBACK, 0), [])

    def test_committed_gl_report_and_mutant_kills(self):
        fb_path = STORE / ac.STORE_DIRS[ac.FALLBACK] / f"{GL_PID}.json"
        acc_path = STORE / ac.STORE_DIRS[ac.ACCELERATED] / f"{GL_PID}.json"
        if not (fb_path.is_file() and acc_path.is_file()):
            self.skipTest("UNMEASURED: committed live GL captures not present yet")

        for path in (fb_path, acc_path):
            with self.subTest(no_host_paths=path.parent.name):
                self.assertIsNone(re.search(r"/Users/|/private/|/tmp/|/home/", path.read_text()))

        r = ac.build_report(STORE, probe_id=GL_PID)
        text = "\n".join(r.lines)
        self.assertFalse(r.failing, text)
        self.assertIn(
            "EVIDENCE hardware_agreement=UNMEASURED acceleration_coverage=GUEST_ONLY incomplete_evidence=hardware-ppc-922",
            text,
        )
        self.assertIn("VERDICT guest_to_guest=PASS hardware_ppc_922=UNMEASURED overall=INCOMPLETE", text)

        # CLI --require-hardware must exit 2 while hardware_ppc_922 is UNMEASURED.
        proc = subprocess.run(
            [sys.executable, str(STORE / "api_compat.py"), "report", "--root", str(STORE), "--probe-id", GL_PID, "--require-hardware"],
            capture_output=True,
            text=True,
            timeout=60,
            check=False,
        )
        self.assertEqual(proc.returncode, 2, proc.stdout + proc.stderr)

        # Mutant kills directly against the committed live captures.
        base = ac.load_capture_file(fb_path)
        obs = ac.load_capture_file(acc_path)
        allow = ac.load_allowlist(STORE / "normalization.json")
        cat = ac.load_catalogue(STORE / "catalogue.json")

        def run(o, c=cat):
            return ac.compare_captures(
                base, o, baseline_profile=ac.FALLBACK, profile=ac.ACCELERATED, catalogue=c, allowlist=allow
            )

        self.assertEqual(run(obs).verdict(), "PASS")
        self.assertNotEqual(base["probe"]["renderer.gl_vendor"], obs["probe"]["renderer.gl_vendor"])
        self.assertEqual(run(ac.mutate_capture_byte(obs, "ortho_quads", "rgb", 9)).verdict(), "FAIL")
        err_mut = copy.deepcopy(obs)
        err_mut["probe"]["case.gl_errors.bad_enum_err"] = "0x0000"
        self.assertEqual(run(err_mut).verdict(), "FAIL")
        stale = {
            "probe_id": GL_PID,
            "profile": ac.ACCELERATED,
            "field": "case.clear_scissor.rgb_sha256",
            "baseline": ac.FALLBACK,
            "expected": base["probe"]["case.clear_scissor.rgb_sha256"],
            "observed": "0" * 64,
            "evidence": "negative control",
            "rationale": "negative control",
            "review_trigger": "always",
            "status": "accepted",
        }
        self.assertEqual(run(obs, cat + [stale]).verdict(), "FAIL")

    def test_committed_gl_captures_match_current_probe_build(self):
        bin_path = TOOLS.parent / "build" / "api-compat-gl-probe" / "ApiCompatGLProbe.bin"
        caps = sorted((STORE / "observations").glob(f"*/{GL_PID}.json"))
        if not bin_path.is_file() or not caps:
            self.skipTest("UNMEASURED: GL probe binary or committed captures absent")
        fork = hashlib.sha256(ac.macbinary_data_fork(bin_path.read_bytes())).hexdigest()
        for path in caps:
            with self.subTest(capture=path.parent.name):
                self.assertEqual(
                    ac.load_capture_file(path)["probe"]["probe_sha256"],
                    fork,
                    "GL probe source changed since the committed live capture; re-run run_gl_live_922.py",
                )


if __name__ == "__main__":
    unittest.main()
