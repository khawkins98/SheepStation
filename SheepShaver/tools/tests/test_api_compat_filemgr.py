"""Issue #205 Section 9A File Manager API compatibility pilot contracts.

Covers the static trap-free audit of ApiCompatFileMgrProbe (with positive controls),
C-to-Python model parity, per-capture integrity, timestamp-only allowlist rules for
cr_dat/md_dat/ticks, mutant kills (data/resource fork digests, Finder type/creator/flags,
shared-ID resource collision, OSErr codes, stale catalogue exceptions), all 8
--require-hardware presence combinations in temporary stores, stage-run/check-repeats,
and offline runner + committed-store contracts.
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
PROBE_DIR = TOOLS / "api-compat-filemgr-probe"
STORE = TOOLS / "api-compat"
if str(STORE) not in sys.path:
    sys.path.insert(0, str(STORE))

import api_compat as ac  # noqa: E402
import filemgr_compat as fc  # noqa: E402

PID = ac.FILEMGR_PROBE_ID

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


class FileMgrTrapFreeAudit(unittest.TestCase):
    """Static trap-free portability audit for ApiCompatFileMgrProbe."""

    def test_probe_sources_carry_no_emulator_traps(self):
        files = sorted(p for p in PROBE_DIR.iterdir() if p.suffix in (".c", ".h", ".r", ".txt"))
        self.assertTrue(any(p.name == "api_compat_filemgr_probe.c" for p in files), files)
        for path in files:
            with self.subTest(path=path.name):
                self.assertEqual(trap_audit(path.read_text()), [], path)

    def test_probe_includes_only_public_interfaces(self):
        src = (PROBE_DIR / "api_compat_filemgr_probe.c").read_text()
        includes = re.findall(r'#include\s+[<"]([^>"]+)[>"]', src)
        self.assertEqual(
            sorted(includes),
            sorted(["Multiverse.h", "stdarg.h", "stddef.h", "stdint.h", "stdio.h", "string.h"]),
        )

    def test_positive_control_catches_injected_traps_and_real_testbench_header(self):
        src = (PROBE_DIR / "api_compat_filemgr_probe.c").read_text()
        self.assertEqual(trap_audit(src), [])
        for injected in (
            '\n#include "testbench_report.h"\n',
            "\nstatic uint16_t kTrap = 0xfe67;\n",
            "\nif (*(uint32_t *)0x2860 == 'SHST') {}\n",
            "\n/* NS_TESTBENCH */\n",
            "\nEmulOp(0);\n",
            '\n__asm__ volatile("nop");\n',
        ):
            with self.subTest(injected=injected.strip()):
                self.assertNotEqual(trap_audit(src + injected), [])

        hdr = TOOLS / "guest-tools-launcher" / "testbench_report.h"
        self.assertIn("16-bit 0xFExx EmulOp opcode", trap_audit(hdr.read_text()))

    def test_cmake_is_clean_room(self):
        cm = (PROBE_DIR / "CMakeLists.txt").read_text()
        self.assertNotIn("guest-tools-launcher", cm)
        self.assertNotIn("target_include_directories", cm)
        self.assertIn("NameRegistryLib", cm)
        self.assertIn("-Wall -Wextra -Werror", cm)

    def test_built_binary_is_free_of_testbench_stub_when_present(self):
        bin_path = TOOLS.parent / "build" / "api-compat-filemgr-probe" / "ApiCompatFileMgrProbe.bin"
        if not bin_path.is_file():
            self.skipTest("UNMEASURED: filemgr probe binary not built in this checkout")
        fork = ac.macbinary_data_fork(bin_path.read_bytes())
        self.assertTrue(fork.startswith(b"Joy!peffpwpc"))
        self.assertNotIn(bytes.fromhex("7600fe67508f"), fork)


class FileMgrModelParity(unittest.TestCase):
    """Keep api_compat_filemgr_probe.c constants synchronized with filemgr_compat.py."""

    def test_c_constants_match_spec(self):
        src = (PROBE_DIR / "api_compat_filemgr_probe.c").read_text()
        spec = fc.FILEMGR_PROBE_SPECS[PID]
        self.assertIn(f'#define PROBE_ID "{PID}"', src)
        self.assertIn(f"kInputSeed = 0x{spec.input_seed:08X}u", src)
        self.assertIn(f"kGuardBytes = {spec.guard_bytes},", src)
        self.assertIn(f"kDumpRowBytes = {spec.dump_row_bytes},", src)
        self.assertIn(f"kSharedResID = {spec.shared_res_id},", src)
        self.assertIn(f"kFinderFlagsMask = 0x{spec.finder_flags_mask:04X}u", src)
        by_name = {b.name: b for b in spec.buffers}
        self.assertIn(f"kDataV1Bytes = {by_name['dual_df_v1'].payload_bytes},", src)
        self.assertIn(f"kRsrcV1Bytes = {by_name['dual_rf_v1'].payload_bytes},", src)
        self.assertIn(f"kDataV2Bytes = {by_name['dual_df_v2'].payload_bytes},", src)
        self.assertIn(f"kResAlphaBytes = {by_name['rsrc_alpha'].payload_bytes},", src)
        self.assertIn(f"kResBetaBytes = {by_name['rsrc_beta'].payload_bytes},", src)
        for token in (
            "0xD1000000u",
            "0xF1000000u",
            "0xD2000000u",
            "0xA1000000u",
            "0xB2000000u",
            "0x7feb352du",
            "0x846ca68bu",
        ):
            self.assertIn(token, src)


class FileMgrIntegrityAndMutantKills(unittest.TestCase):
    """Per-capture checks, allowlist protections, and mutant kills for File Manager."""

    def setUp(self):
        self.allow = ac.load_allowlist(STORE / "normalization.json")
        self.base = ac.synthesize_capture(ac.FALLBACK, PID)
        self.obs = ac.synthesize_capture(ac.ACCELERATED, PID)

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

    def test_capture_round_trips_and_passes_integrity(self):
        text = ac.render_probe_text(self.base["probe"], self.base["dumps"])
        parsed = ac.parse_probe_text(text)
        self.assertEqual(parsed["probe"], self.base["probe"])
        self.assertEqual(parsed["dumps"], self.base["dumps"])
        self.assertEqual(ac.check_capture(self.base, store_profile=ac.FALLBACK), [])

    def test_allowlist_normalizes_ticks_and_cr_md_timestamps_only(self):
        obs = copy.deepcopy(self.obs)
        obs["probe"]["ticks_start"] = "84210"
        obs["probe"]["ticks_end"] = "84399"
        obs["probe"]["case.catalog_meta.cr_dat"] = "0xe7369999"
        obs["probe"]["case.catalog_meta.md_dat"] = "0xe736999a"
        self.assertEqual(self.cmp(obs).verdict(), "PASS")

    def test_allowlist_refuses_protected_filemgr_fields(self):
        for pattern in (
            "case.dual_df_v1.payload_sha256",
            "case.dual_rf_v1.head_guard_sha256",
            "case.dual_fork.rf_after_df_overwrite_sha256",
            "case.catalog_meta.updated_fd_type",
            "case.catalog_meta.updated_fd_creator",
            "case.catalog_meta.updated_fd_flags",
            "case.catalog_meta.data_lg_len",
            "case.catalog_meta.rsrc_py_len",
            "case.rsrc_identity.count_alpha_before",
            "case.rsrc_identity.shared_res_id",
            "case.rsrc_identity.beta_after_sha256",
            "case.error_codes.fnf_open_err",
            "case.error_codes.dup_create_err",
            "case.error_codes.eof_read_err",
            "case.error_codes.res_not_found_err",
            "case.error_codes.bdnam_err",
            "case.error_codes.rfnum_err",
            "case.cleanup.dir_gone_err",
        ):
            with self.subTest(pattern=pattern):
                with self.assertRaises(ac.CaptureError):
                    ac.validate_allowlist([{"field": pattern, "class": "timestamp", "reason": "x"}])

    def test_dump_only_mutation_triggers_self_digest_mismatch(self):
        bad = ac.mutate_capture_byte(self.base, "dual_rf_v1", "payload", 9, keep_probe_digests=True)
        kinds = {f.kind for f in ac.check_capture(bad, store_profile=ac.FALLBACK)}
        self.assertIn("SELF_DIGEST_MISMATCH", kinds)
        self.assertIn("MODEL_MISMATCH", kinds)

    def test_mutant_kill_data_and_rsrc_fork_digests(self):
        for buf_name in ("dual_df_v1", "dual_rf_v1", "dual_df_v2", "rsrc_alpha", "rsrc_beta"):
            for region, fld in (
                ("head_guard", "head_guard_sha256"),
                ("payload", "payload_sha256"),
                ("tail_guard", "tail_guard_sha256"),
            ):
                with self.subTest(buf=buf_name, region=region):
                    mutated = ac.mutate_capture_byte(self.obs, buf_name, region, 7)
                    c = self.cmp(mutated)
                    self.assertEqual(c.verdict(), "FAIL")
                    self.assertEqual(self.verdicts(c).get(f"case.{buf_name}.{fld}"), ac.UNEXPLAINED_DIFF)

        # Cross-fork isolation digest flip (writing data fork corrupted resource fork).
        iso = copy.deepcopy(self.obs)
        iso["probe"]["case.dual_fork.rf_after_df_overwrite_sha256"] = "0" * 64
        iso["probe"]["case.dual_fork.rf_isolated_from_df_overwrite"] = "0"
        c = self.cmp(iso)
        self.assertEqual(c.verdict(), "FAIL")
        self.assertEqual(
            self.verdicts(c)["case.dual_fork.rf_after_df_overwrite_sha256"], ac.UNEXPLAINED_DIFF
        )

    def test_mutant_kill_finder_type_creator_and_flags(self):
        for fld, mutated in (
            ("case.catalog_meta.updated_fd_type", "0x54455854"),
            ("case.catalog_meta.updated_fd_creator", "0x74747874"),
            ("case.catalog_meta.updated_fd_flags", "0x0000"),
            ("case.catalog_meta.cat_fd_type", "0x54455854"),
            ("case.catalog_meta.cat_fd_creator", "0x74747874"),
        ):
            with self.subTest(field=fld):
                obs = copy.deepcopy(self.obs)
                obs["probe"][fld] = mutated
                c = self.cmp(obs)
                self.assertEqual(c.verdict(), "FAIL")
                self.assertEqual(self.verdicts(c), {fld: ac.UNEXPLAINED_DIFF})
                findings = ac.check_capture(obs, store_profile=ac.ACCELERATED)
                self.assertTrue(any(f.kind == "MODEL_MISMATCH" and not f.advisory and f.field == fld for f in findings))

    def test_mutant_kill_shared_id_resource_collision(self):
        # Two distinct resource types sharing ID 128 collide or removing one damages the other.
        collided = copy.deepcopy(self.obs)
        collided["probe"]["case.rsrc_identity.beta_after_sha256"] = collided["probe"][
            "case.rsrc_alpha.payload_sha256"
        ]
        collided["probe"]["case.rsrc_identity.beta_preserved"] = "0"
        collided["probe"]["case.rsrc_identity.count_beta_after"] = "0"
        c = self.cmp(collided)
        self.assertEqual(c.verdict(), "FAIL")
        self.assertEqual(self.verdicts(c)["case.rsrc_identity.beta_after_sha256"], ac.UNEXPLAINED_DIFF)
        self.assertEqual(self.verdicts(c)["case.rsrc_identity.count_beta_after"], ac.UNEXPLAINED_DIFF)

        same_payload = copy.deepcopy(self.obs)
        same_payload["probe"]["case.rsrc_identity.payloads_distinct"] = "0"
        self.assertEqual(self.cmp(same_payload).verdict(), "FAIL")

    def test_mutant_kill_oserr_flips(self):
        for fld, flipped in (
            ("case.error_codes.fnf_open_err", "0"),
            ("case.error_codes.dup_create_err", "0"),
            ("case.error_codes.eof_read_err", "0"),
            ("case.error_codes.res_not_found_err", "0"),
            ("case.error_codes.bdnam_err", "-43"),
            ("case.error_codes.rfnum_err", "-50"),
            ("case.catalog_meta.dir_after_delete_err", "0"),
            ("case.cleanup.dir_gone_err", "0"),
        ):
            with self.subTest(field=fld):
                obs = copy.deepcopy(self.obs)
                obs["probe"][fld] = flipped
                c = self.cmp(obs)
                self.assertEqual(c.verdict(), "FAIL")
                self.assertEqual(self.verdicts(c), {fld: ac.UNEXPLAINED_DIFF})
                findings = ac.check_capture(obs, store_profile=ac.ACCELERATED)
                self.assertTrue(any(f.kind == "MODEL_MISMATCH" and not f.advisory and f.field == fld for f in findings))

    def test_mutant_kill_stale_catalogue_exception(self):
        stale = {
            "probe_id": PID,
            "profile": ac.ACCELERATED,
            "field": "case.error_codes.dup_create_err",
            "baseline": ac.FALLBACK,
            "expected": "-48",
            "observed": "-43",
            "evidence": "old run",
            "rationale": "resolved since",
            "review_trigger": "any",
            "status": "accepted",
        }
        c = self.cmp(self.obs, [stale])
        self.assertEqual(c.verdict(), "FAIL")
        self.assertEqual(len(c.stale), 1)
        self.assertIn("no longer differs", c.stale[0])

    def test_hardware_model_mismatch_is_advisory_while_emulators_enforce(self):
        hw = copy.deepcopy(ac.synthesize_capture(ac.HARDWARE, PID))
        hw["probe"]["case.error_codes.bdnam_err"] = "-43"
        hw_findings = ac.check_capture(hw, store_profile=ac.HARDWARE)
        self.assertEqual(len(hw_findings), 1)
        self.assertEqual(hw_findings[0].kind, "MODEL_MISMATCH")
        self.assertTrue(hw_findings[0].advisory)

        for emu_profile in (ac.FALLBACK, ac.ACCELERATED):
            with self.subTest(profile=emu_profile):
                emu = copy.deepcopy(ac.synthesize_capture(emu_profile, PID))
                emu["probe"]["case.error_codes.bdnam_err"] = "-43"
                emu_findings = ac.check_capture(emu, store_profile=emu_profile)
                self.assertEqual(len(emu_findings), 1)
                self.assertEqual(emu_findings[0].kind, "MODEL_MISMATCH")
                self.assertFalse(emu_findings[0].advisory)

    def test_invalid_physical_fork_length_fails_model_check(self):
        bad = copy.deepcopy(self.base)
        bad["probe"]["case.catalog_meta.data_py_len"] = "512"  # < data_lg_len (1024)
        findings = ac.check_capture(bad, store_profile=ac.FALLBACK)
        self.assertTrue(
            any(f.kind == "MODEL_MISMATCH" and f.field == "case.catalog_meta.data_py_len" for f in findings)
        )


class FileMgrStoresAndRequireHardware(unittest.TestCase):
    """Strict 3-pair --require-hardware and stage-run/check-repeats in temp stores only."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="api-compat-filemgr-test-"))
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

    def test_all_eight_presence_combinations_and_missing_profile_mismatch(self):
        att = {"operator": "o", "machine": "PowerMac3,1", "captured_on": "2027-01-01", "medium": "9.2.2"}
        hw = ac.synthesize_capture(ac.HARDWARE, PID)
        hw["attestation"] = att
        fb = ac.synthesize_capture(ac.FALLBACK, PID)
        acc = ac.synthesize_capture(ac.ACCELERATED, PID)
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

                rc_ord, out_ord = _quiet(ac.main, ["report", "--root", str(self.tmp), "--probe-id", PID])
                self.assertEqual(rc_ord, 0, out_ord)
                self.assertIn(want_evidence, out_ord)
                self.assertIn(want_verdict, out_ord)

                rc_strict, out_strict = _quiet(
                    ac.main, ["report", "--root", str(self.tmp), "--probe-id", PID, "--require-hardware"]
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
        acc_bad["probe"]["case.error_codes.bdnam_err"] = "-43"
        self.put(ac.ACCELERATED, acc_bad)
        for strict in (False, True):
            argv = ["report", "--root", str(self.tmp), "--probe-id", PID] + (
                ["--require-hardware"] if strict else []
            )
            rc, out = _quiet(ac.main, argv)
            self.assertEqual(rc, 1, out)
            self.assertIn("EVIDENCE hardware_agreement=FAIL acceleration_coverage=FAIL", out)
            self.assertIn("overall=FAIL", out)

        # Missing accelerated profile + actual hardware-vs-fallback mismatch must FAIL (exit 1).
        (self.tmp / ac.STORE_DIRS[ac.ACCELERATED] / f"{PID}.json").unlink()
        fb_mismatch = copy.deepcopy(fb)
        fb_mismatch["probe"]["vm_state"] = "off"
        self.put(ac.FALLBACK, fb_mismatch)
        for strict in (False, True):
            argv = ["report", "--root", str(self.tmp), "--probe-id", PID] + (
                ["--require-hardware"] if strict else []
            )
            rc, out = _quiet(ac.main, argv)
            self.assertEqual(rc, 1, out)
            self.assertIn("overall=FAIL", out)

    def test_stage_run_and_check_repeats(self):
        r1 = ac.synthesize_capture(ac.FALLBACK, PID)
        r2 = copy.deepcopy(r1)
        r2["probe"]["ticks_start"] = "7000"
        r2["probe"]["ticks_end"] = "7042"
        r2["probe"]["case.catalog_meta.cr_dat"] = "0xe736aa00"
        r2["probe"]["case.catalog_meta.md_dat"] = "0xe736aa01"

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
        self.assertIn(f"REPEATABLE profile={ac.FALLBACK} runs=2 probe_id={PID}", out)

        # Drift in a model-valid non-allowlisted field (e.g., physical fork length) fails repeatability.
        r3 = copy.deepcopy(r1)
        r3["probe"]["case.catalog_meta.data_py_len"] = "8192"
        ac.stage_raw_run(ac.render_probe_text(r3["probe"], r3["dumps"]), run_dir=d3, profile=ac.FALLBACK)
        rc_drift, out_drift = _quiet(
            ac.main,
            ["check-repeats", "--profile", ac.FALLBACK, "--allowlist", str(self.tmp / "normalization.json"), str(d1), str(d3)],
        )
        self.assertEqual(rc_drift, 1, out_drift)
        self.assertIn("REPEAT_DRIFT run=1 field=case.catalog_meta.data_py_len", out_drift)

        # On hardware-ppc-922 (where MODEL_MISMATCH is advisory), a 1-byte fork drift fails as REPEAT_DRIFT.
        att = {"operator": "o", "machine": "PowerMac3,1", "captured_on": "2027-01-01", "medium": "9.2.2"}
        h1 = ac.synthesize_capture(ac.HARDWARE, PID)
        h2 = ac.mutate_capture_byte(copy.deepcopy(h1), "dual_df_v2", "payload", 3)
        hd1 = self.tmp / "hw-repeats" / "run-01"
        hd2 = self.tmp / "hw-repeats" / "run-02"
        ac.stage_raw_run(ac.render_probe_text(h1["probe"], h1["dumps"]), run_dir=hd1, profile=ac.HARDWARE, attestation=att)
        ac.stage_raw_run(ac.render_probe_text(h2["probe"], h2["dumps"]), run_dir=hd2, profile=ac.HARDWARE, attestation=att)
        rc_hw, out_hw = _quiet(
            ac.main,
            ["check-repeats", "--profile", ac.HARDWARE, "--allowlist", str(self.tmp / "normalization.json"), str(hd1), str(hd2)],
        )
        self.assertEqual(rc_hw, 1, out_hw)
        self.assertIn("ADVISORY MODEL_MISMATCH profile=hardware-ppc-922 field=dump.dual_df_v2", out_hw)
        self.assertIn("REPEAT_DRIFT run=1 field=case.dual_df_v2.payload_sha256", out_hw)


class FileMgrLiveRunnerAndCommittedStore(unittest.TestCase):
    """Offline contracts for run_filemgr_live_922.py and committed File Manager store state."""

    @classmethod
    def setUpClass(cls):
        import run_filemgr_live_922

        cls.live = run_filemgr_live_922

    def test_runner_targets_guest_fallback_and_pins_env(self):
        self.assertEqual(self.live.ACTIVE_ROUTE, ac.FALLBACK)
        self.assertEqual(self.live.PROFILE, "newworld-native-product-v0228")
        self.assertEqual(self.live.RTC_EPOCH, "3879103029")
        env = self.live.filemgr_env()
        self.assertEqual(env["NS_RTC_EPOCH"], "3879103029")
        self.assertEqual(env["NS_M18_GUEST_VM_OFF"], "0")
        self.assertNotIn("NS_GATES_SKIP_HOST_LOCK", env)

    def test_title_regex_accepts_done_and_fail_only(self):
        rx = self.live.PROBE_TITLE_RE
        line = "[APP] frontApp='ApiCompatFileMgrProbe' modal=0 win=0x1a2b title='{}' ticks=321"
        self.assertEqual(rx.search(line.format("API FileMgr Done")).group(1), "API FileMgr Done")
        self.assertEqual(rx.search(line.format("API FileMgr Fail")).group(1), "API FileMgr Fail")
        self.assertIsNone(rx.search(line.format("Untitled")))

    def test_committed_filemgr_report_marks_hardware_unmeasured_and_accel_not_applicable(self):
        self.assertFalse((STORE / ac.STORE_DIRS[ac.ACCELERATED] / f"{PID}.json").exists())
        r = ac.build_report(STORE, probe_id=PID)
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

        proc = subprocess.run(
            [sys.executable, str(STORE / "api_compat.py"), "report", "--root", str(STORE), "--probe-id", PID, "--require-hardware"],
            capture_output=True,
            text=True,
            timeout=60,
            check=False,
        )
        self.assertEqual(proc.returncode, 2, proc.stdout + proc.stderr)

    def test_mutant_kills_on_committed_filemgr_capture(self):
        cap_path = STORE / ac.STORE_DIRS[ac.FALLBACK] / f"{PID}.json"
        if not cap_path.is_file():
            self.skipTest("UNMEASURED: no committed live filemgr capture")
        text = cap_path.read_text()
        self.assertIsNone(re.search(r"/Users/|/private/|/tmp/|/home/", text))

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
        self.assertEqual(run(ac.mutate_capture_byte(obs, "dual_rf_v1", "payload", 11)).verdict(), "FAIL")
        bad_type = copy.deepcopy(obs)
        bad_type["probe"]["case.catalog_meta.updated_fd_type"] = "0x54455854"
        self.assertEqual(run(bad_type).verdict(), "FAIL")
        bad_rsrc = copy.deepcopy(obs)
        bad_rsrc["probe"]["case.rsrc_identity.beta_after_sha256"] = "0" * 64
        self.assertEqual(run(bad_rsrc).verdict(), "FAIL")
        bad_err = copy.deepcopy(obs)
        bad_err["probe"]["case.error_codes.rfnum_err"] = "0"
        self.assertEqual(run(bad_err).verdict(), "FAIL")
        stale = {
            "probe_id": PID,
            "profile": ac.ACCELERATED,
            "field": "case.error_codes.dup_create_err",
            "baseline": ac.FALLBACK,
            "expected": "-48",
            "observed": "-43",
            "evidence": "negative control",
            "rationale": "negative control",
            "review_trigger": "always",
            "status": "accepted",
        }
        self.assertEqual(run(obs, cat + [stale]).verdict(), "FAIL")

    def test_committed_filemgr_capture_matches_current_probe_build(self):
        bin_path = TOOLS.parent / "build" / "api-compat-filemgr-probe" / "ApiCompatFileMgrProbe.bin"
        cap_path = STORE / ac.STORE_DIRS[ac.FALLBACK] / f"{PID}.json"
        if not (bin_path.is_file() and cap_path.is_file()):
            self.skipTest("UNMEASURED: filemgr probe binary or committed capture absent")
        fork = hashlib.sha256(ac.macbinary_data_fork(bin_path.read_bytes())).hexdigest()
        self.assertEqual(
            ac.load_capture_file(cap_path)["probe"]["probe_sha256"],
            fork,
            "filemgr probe source changed since the committed live capture; re-run run_filemgr_live_922.py",
        )


if __name__ == "__main__":
    unittest.main()
