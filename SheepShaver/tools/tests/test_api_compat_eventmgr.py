"""Issue #205 Section 9A Event Manager ordering compatibility pilot tests.

Covers the trap-free static audit + positive controls for ApiCompatEventMgrProbe,
C/host model parity, allowlist protection of Event Manager fields, mutant kills
(FIFO swap, EventAvail consuming an event, mask filter leak, FlushEvents stopMask
failure, OSErr flip, transcript/guard corruption, stale catalogue exception),
ADVISORY MODEL_MISMATCH for hardware vs hard failure for emulator observations,
stage-run/check-repeats repeatability checks, all 8 --require-hardware presence
combinations in temporary stores only, and committed store / runner invariants.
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
PROBE_DIR = TOOLS / "api-compat-eventmgr-probe"
STORE = TOOLS / "api-compat"
if str(STORE) not in sys.path:
    sys.path.insert(0, str(STORE))

import api_compat as ac  # noqa: E402
import eventmgr_compat as ec  # noqa: E402

PID = ac.EVENTMGR_PROBE_ID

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


class EventMgrTrapFreeAudit(unittest.TestCase):
    """Static trap-free portability audit + positive controls for ApiCompatEventMgrProbe."""

    def test_probe_sources_carry_no_emulator_traps(self):
        files = sorted(p for p in PROBE_DIR.iterdir() if p.suffix in (".c", ".h", ".r", ".txt"))
        self.assertTrue(any(p.name == "api_compat_eventmgr_probe.c" for p in files), files)
        for path in files:
            with self.subTest(path=path.name):
                self.assertEqual(trap_audit(path.read_text()), [], path)

    def test_probe_includes_only_public_interfaces(self):
        src = (PROBE_DIR / "api_compat_eventmgr_probe.c").read_text()
        includes = re.findall(r'#include\s+[<"]([^>"]+)[>"]', src)
        self.assertEqual(
            sorted(includes),
            sorted(["Multiverse.h", "stdarg.h", "stddef.h", "stdint.h", "stdio.h", "string.h"]),
        )

    def test_positive_control_catches_injected_traps(self):
        src = (PROBE_DIR / "api_compat_eventmgr_probe.c").read_text()
        self.assertEqual(trap_audit(src), [])
        for injected in (
            '\n#include "testbench_report.h"\n',
            "\nstatic uint16_t kTrap = 0xfe67;\n",
            "\nif (*(uint32_t *)0x2860 == 'SHST') {}\n",
            '\n__asm__ volatile("nop");\n',
            "\n/* NS_TESTBENCH */\n",
            "\nEmulOp(OP_DEBUG_STR);\n",
        ):
            with self.subTest(injected=injected.strip()):
                self.assertNotEqual(trap_audit(src + injected), [])

    def test_positive_control_flags_real_testbench_header(self):
        hdr = TOOLS / "guest-tools-launcher" / "testbench_report.h"
        self.assertIn("16-bit 0xFExx EmulOp opcode", trap_audit(hdr.read_text()))

    def test_cmake_is_clean_room(self):
        cm = (PROBE_DIR / "CMakeLists.txt").read_text()
        self.assertNotIn("guest-tools-launcher", cm)
        self.assertNotIn("target_include_directories", cm)
        self.assertIn("NameRegistryLib", cm)
        self.assertIn("-Werror", cm)

    def test_built_binary_is_free_of_testbench_stub_when_present(self):
        bin_path = TOOLS.parent / "build" / "api-compat-eventmgr-probe" / "ApiCompatEventMgrProbe.bin"
        if not bin_path.is_file():
            self.skipTest("UNMEASURED: eventmgr probe binary not built in this checkout")
        fork = ac.macbinary_data_fork(bin_path.read_bytes())
        self.assertTrue(fork.startswith(b"Joy!peffpwpc"))
        self.assertNotIn(bytes.fromhex("7600fe67508f"), fork)


class EventMgrModelParity(unittest.TestCase):
    """Keep api_compat_eventmgr_probe.c constants synchronized with eventmgr_compat.py."""

    def test_c_constants_match_host_spec(self):
        src = (PROBE_DIR / "api_compat_eventmgr_probe.c").read_text()
        spec = ec.EVENTMGR_PROBE_SPECS[PID]
        self.assertIn(f'#define PROBE_ID "{PID}"', src)
        self.assertIn(f"kInputSeed = 0x{spec.input_seed:08X}u", src)
        self.assertIn(f"kGuardBytes = {spec.guard_bytes},", src)
        self.assertIn(f"kTranscriptSlots = {spec.slot_count},", src)
        self.assertIn(f"kTranscriptSlotBytes = {spec.slot_bytes},", src)
        self.assertIn(f"kDumpRowBytes = {spec.dump_row_bytes},", src)
        for token in (
            "3:0x00000041,4:0x00000142,5:0x00000243,12:0x41505031,13:0x41505032",
            "12:0x4d313031,4:0x00001142,13:0x4d323032,3:0x00001041,3:0x00001243",
            "12:0x53544f50:0x1180,3:0x00002243:0x0a80,13:0x4b454550:0x1280",
            "13:0x53555256,4:0x00003246",
            "3:0x00004141,13:0x4f4b3232",
            "12:0x52535431,4:0x00004242",
        ):
            self.assertIn(token, src)


class EventMgrIntegrityAndMutantKills(unittest.TestCase):
    """Per-capture checks, allowlist guards, and mandatory mutant kills."""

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

    def test_synthetic_capture_round_trips_and_passes_integrity(self):
        text = ac.render_probe_text(self.base["probe"], self.base["dumps"])
        parsed = ac.parse_probe_text(text)
        self.assertEqual(parsed["probe"], self.base["probe"])
        self.assertEqual(parsed["dumps"], self.base["dumps"])
        self.assertEqual(ac.check_capture(self.base, store_profile=ac.FALLBACK), [])

    def test_allowlist_normalizes_ticks_and_qel_addresses_only(self):
        obs = copy.deepcopy(self.obs)
        obs["probe"]["ticks_start"] = "80000"
        obs["probe"]["ticks_end"] = "80045"
        obs["probe"]["case.fifo_peek_dequeue.elapsed_ticks"] = "19"
        obs["probe"]["case.mask_filtering.elapsed_ticks"] = "7"
        obs["probe"]["case.modifier_and_flush_stop.elapsed_ticks"] = "11"
        obs["probe"]["case.mask_oserr.elapsed_ticks"] = "4"
        obs["probe"]["case.fifo_peek_dequeue.qel1_addr"] = "0x0f010000"
        obs["probe"]["case.fifo_peek_dequeue.qel3_addr"] = "0x0f010040"
        obs["probe"]["case.modifier_and_flush_stop.qel_stop_addr"] = "0x0f010080"
        obs["probe"]["case.mask_oserr.qel_restored_addr"] = "0x0f0100c0"
        self.assertEqual(self.cmp(obs).verdict(), "PASS")

    def test_allowlist_refuses_protected_eventmgr_fields(self):
        for pattern in (
            "case.fifo_peek_dequeue.dequeue_order",
            "case.fifo_peek_dequeue.peek_non_destructive",
            "case.mask_filtering.dequeue_order",
            "case.mask_filtering.masked_peek_app2",
            "case.modifier_and_flush_stop.survivor_order",
            "case.modifier_and_flush_stop.selective_flush_order",
            "case.mask_oserr.blocked_app1_err",
            "case.mask_oserr.restored_qel_valid",
            "case.transcript.transcript_sha256",
            "case.transcript.head_guard_sha256",
            "case.transcript.tail_guard_sha256",
            "case.*.dequeue_order",
            "case.*.post_errs",
        ):
            with self.subTest(pattern=pattern):
                with self.assertRaises(ac.CaptureError):
                    ac.validate_allowlist([{"field": pattern, "class": "timestamp", "reason": "x"}])

    def test_mutant_kill_fifo_swap(self):
        obs = copy.deepcopy(self.obs)
        obs["probe"]["case.fifo_peek_dequeue.dequeue_order"] = (
            "4:0x00000142,3:0x00000041,5:0x00000243,12:0x41505031,13:0x41505032"
        )
        c = self.cmp(obs)
        self.assertEqual(c.verdict(), "FAIL")
        self.assertEqual(self.verdicts(c), {"case.fifo_peek_dequeue.dequeue_order": ac.UNEXPLAINED_DIFF})
        findings = ac.check_capture(obs, store_profile=ac.ACCELERATED)
        self.assertTrue(
            any(f.kind == "MODEL_MISMATCH" and not f.advisory and f.field == "case.fifo_peek_dequeue.dequeue_order" for f in findings)
        )

    def test_mutant_kill_eventavail_consuming_event(self):
        obs = copy.deepcopy(self.obs)
        obs["probe"]["case.fifo_peek_dequeue.peek2_event"] = "4:0x00000142"
        obs["probe"]["case.fifo_peek_dequeue.peek_non_destructive"] = "0"
        obs["probe"]["case.fifo_peek_dequeue.dequeue_count"] = "4"
        c = self.cmp(obs)
        self.assertEqual(c.verdict(), "FAIL")
        self.assertEqual(self.verdicts(c)["case.fifo_peek_dequeue.peek_non_destructive"], ac.UNEXPLAINED_DIFF)
        self.assertEqual(self.verdicts(c)["case.fifo_peek_dequeue.peek2_event"], ac.UNEXPLAINED_DIFF)
        self.assertEqual(self.verdicts(c)["case.fifo_peek_dequeue.dequeue_count"], ac.UNEXPLAINED_DIFF)

    def test_mutant_kill_mask_filter_leak(self):
        obs = copy.deepcopy(self.obs)
        obs["probe"]["case.mask_filtering.dequeue_order"] = (
            "3:0x00001041,12:0x4d313031,4:0x00001142,13:0x4d323032,3:0x00001243"
        )
        c = self.cmp(obs)
        self.assertEqual(c.verdict(), "FAIL")
        self.assertEqual(self.verdicts(c), {"case.mask_filtering.dequeue_order": ac.UNEXPLAINED_DIFF})

    def test_mutant_kill_flushevents_stopmask_failure(self):
        # Simulates FlushEvents(everyEvent, app1Mask) failing to halt at app1Evt and
        # dropping the trailing keyDown event that sat after the stop barrier.
        obs = copy.deepcopy(self.obs)
        obs["probe"]["case.modifier_and_flush_stop.survivor_count"] = "2"
        obs["probe"]["case.modifier_and_flush_stop.survivor_order"] = (
            "12:0x53544f50:0x1180,13:0x4b454550:0x1280"
        )
        c = self.cmp(obs)
        self.assertEqual(c.verdict(), "FAIL")
        self.assertEqual(self.verdicts(c)["case.modifier_and_flush_stop.survivor_count"], ac.UNEXPLAINED_DIFF)
        self.assertEqual(self.verdicts(c)["case.modifier_and_flush_stop.survivor_order"], ac.UNEXPLAINED_DIFF)

    def test_mutant_kill_oserr_flip(self):
        for field, flipped in (
            ("case.mask_oserr.blocked_app1_err", "0"),
            ("case.mask_oserr.blocked_keyup_err", "0"),
            ("case.mask_oserr.restored_app1_err", "1"),
            ("case.mask_oserr.restored_keyup_err", "1"),
        ):
            with self.subTest(field=field):
                obs = copy.deepcopy(self.obs)
                obs["probe"][field] = flipped
                c = self.cmp(obs)
                self.assertEqual(c.verdict(), "FAIL")
                self.assertEqual(self.verdicts(c), {field: ac.UNEXPLAINED_DIFF})

    def test_mutant_kill_transcript_and_guard_bytes(self):
        for region, fld in (
            ("head_guard", "head_guard_sha256"),
            ("transcript", "transcript_sha256"),
            ("tail_guard", "tail_guard_sha256"),
        ):
            with self.subTest(region=region):
                mutated = ac.mutate_capture_byte(self.obs, "transcript", region, 3)
                c = self.cmp(mutated)
                self.assertEqual(c.verdict(), "FAIL")
                self.assertEqual(self.verdicts(c).get(f"case.transcript.{fld}"), ac.UNEXPLAINED_DIFF)

        # Dump-only corruption triggers SELF_DIGEST_MISMATCH even on hardware captures.
        hw_corrupt = ac.mutate_capture_byte(
            ac.synthesize_capture(ac.HARDWARE, PID), "transcript", "transcript", 7, keep_probe_digests=True
        )
        blocking = [f for f in ac.check_capture(hw_corrupt, store_profile=ac.HARDWARE) if not f.advisory]
        self.assertEqual({f.kind for f in blocking}, {"SELF_DIGEST_MISMATCH"})

    def test_mutant_kill_stale_catalogue_exception(self):
        stale = {
            "probe_id": PID,
            "profile": ac.ACCELERATED,
            "field": "case.mask_oserr.blocked_app1_err",
            "baseline": ac.FALLBACK,
            "expected": "1",
            "observed": "0",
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
        hw["probe"]["case.mask_oserr.blocked_app1_err"] = "0"
        hw_findings = ac.check_capture(hw, store_profile=ac.HARDWARE)
        self.assertEqual(len(hw_findings), 1)
        self.assertEqual(hw_findings[0].kind, "MODEL_MISMATCH")
        self.assertTrue(hw_findings[0].advisory)

        for emu_profile in (ac.FALLBACK, ac.ACCELERATED):
            with self.subTest(profile=emu_profile):
                emu = copy.deepcopy(ac.synthesize_capture(emu_profile, PID))
                emu["probe"]["case.mask_oserr.blocked_app1_err"] = "0"
                emu_findings = ac.check_capture(emu, store_profile=emu_profile)
                self.assertEqual(len(emu_findings), 1)
                self.assertEqual(emu_findings[0].kind, "MODEL_MISMATCH")
                self.assertFalse(emu_findings[0].advisory)


class EventMgrStoresAndRequireHardware(unittest.TestCase):
    """Strict 3-pair --require-hardware and stage-run/check-repeats (temp stores only)."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="api-compat-eventmgr-test-"))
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

    def test_all_eight_presence_combinations_for_eventmgr_probe(self):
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
        acc_bad["probe"]["case.mask_oserr.blocked_app1_err"] = "0"
        self.put(ac.ACCELERATED, acc_bad)
        for strict in (False, True):
            argv = ["report", "--root", str(self.tmp), "--probe-id", PID] + (
                ["--require-hardware"] if strict else []
            )
            rc, out = _quiet(ac.main, argv)
            self.assertEqual(rc, 1, out)
            self.assertIn("EVIDENCE hardware_agreement=FAIL acceleration_coverage=FAIL", out)
            self.assertIn("overall=FAIL", out)
        (self.tmp / ac.STORE_DIRS[ac.ACCELERATED] / f"{PID}.json").unlink()

        # Subprocess CLI spot-check on hardware only (guest removed -> must exit 2, INCOMPLETE).
        (self.tmp / ac.STORE_DIRS[ac.FALLBACK] / f"{PID}.json").unlink()
        proc = subprocess.run(
            [
                sys.executable,
                str(STORE / "api_compat.py"),
                "report",
                "--root",
                str(self.tmp),
                "--probe-id",
                PID,
                "--require-hardware",
            ],
            capture_output=True,
            text=True,
            timeout=60,
            check=False,
        )
        self.assertEqual(proc.returncode, 2, proc.stdout + proc.stderr)
        self.assertIn(
            "VERDICT guest_to_guest=NOT_APPLICABLE hardware_ppc_922=MEASURED overall=INCOMPLETE", proc.stdout
        )

    def test_stage_run_and_check_repeats_for_eventmgr_probe(self):
        r1 = ac.synthesize_capture(ac.FALLBACK, PID)
        r2 = copy.deepcopy(r1)
        r2["probe"]["ticks_start"] = "4000"
        r2["probe"]["ticks_end"] = "4010"
        r2["probe"]["case.fifo_peek_dequeue.elapsed_ticks"] = "9"
        r2["probe"]["case.fifo_peek_dequeue.qel1_addr"] = "0x12340000"
        r2["probe"]["case.mask_oserr.qel_restored_addr"] = "0x12340080"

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

        r3 = copy.deepcopy(r1)
        r3["probe"]["case.modifier_and_flush_stop.survivor_order"] = (
            "12:0x53544f50:0x1180,13:0x4b454550:0x1280"
        )
        r3["probe"]["case.modifier_and_flush_stop.survivor_count"] = "2"
        ac.stage_raw_run(ac.render_probe_text(r3["probe"], r3["dumps"]), run_dir=d3, profile=ac.FALLBACK)
        rc_drift, out_drift = _quiet(
            ac.main,
            ["check-repeats", "--profile", ac.FALLBACK, "--allowlist", str(self.tmp / "normalization.json"), str(d1), str(d3)],
        )
        self.assertEqual(rc_drift, 1, out_drift)
        self.assertIn("REPEAT_FAILED", out_drift)


class EventMgrLiveRunnerAndCommittedStore(unittest.TestCase):
    """Offline contracts for run_eventmgr_live_922.py and committed Event Manager store."""

    @classmethod
    def setUpClass(cls):
        import run_eventmgr_live_922

        cls.live = run_eventmgr_live_922

    def test_runner_targets_guest_fallback_only(self):
        self.assertEqual(self.live.ACTIVE_ROUTE, ac.FALLBACK)
        self.assertEqual(self.live.PROFILE, "newworld-native-product-v0228")
        self.assertEqual(self.live.RTC_EPOCH, "3879103029")
        env = self.live.eventmgr_env()
        self.assertEqual(env["NS_RTC_EPOCH"], "3879103029")
        self.assertEqual(env["NS_M18_GUEST_VM_OFF"], "0")
        self.assertNotIn("NS_GATES_SKIP_HOST_LOCK", env)

    def test_title_regex_accepts_done_and_fail_only(self):
        rx = self.live.PROBE_TITLE_RE
        line = "[APP] frontApp='ApiCompatEventMgrProbe' modal=0 win=0x1a2b title='{}' ticks=456"
        self.assertEqual(rx.search(line.format("API EventMgr Done")).group(1), "API EventMgr Done")
        self.assertEqual(rx.search(line.format("API EventMgr Fail")).group(1), "API EventMgr Fail")
        self.assertIsNone(rx.search(line.format("Untitled")))

    def test_committed_eventmgr_report_marks_hardware_unmeasured_and_accel_not_applicable(self):
        self.assertFalse((STORE / ac.STORE_DIRS[ac.ACCELERATED] / f"{PID}.json").exists())
        self.assertTrue((STORE / ac.STORE_DIRS[ac.HARDWARE] / "UNMEASURED").is_file())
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

    def test_mutant_kills_on_committed_eventmgr_capture(self):
        cap_path = STORE / ac.STORE_DIRS[ac.FALLBACK] / f"{PID}.json"
        if not cap_path.is_file():
            self.skipTest("UNMEASURED: no committed live eventmgr capture")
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
        swapped["probe"]["case.fifo_peek_dequeue.dequeue_order"] = (
            "4:0x00000142,3:0x00000041,5:0x00000243,12:0x41505031,13:0x41505032"
        )
        self.assertEqual(run(swapped).verdict(), "FAIL")
        leaked = copy.deepcopy(obs)
        leaked["probe"]["case.mask_filtering.dequeue_order"] = (
            "3:0x00001041,12:0x4d313031,4:0x00001142,13:0x4d323032,3:0x00001243"
        )
        self.assertEqual(run(leaked).verdict(), "FAIL")
        flipped = copy.deepcopy(obs)
        flipped["probe"]["case.mask_oserr.blocked_app1_err"] = "0"
        self.assertEqual(run(flipped).verdict(), "FAIL")
        stale = {
            "probe_id": PID,
            "profile": ac.ACCELERATED,
            "field": "case.mask_oserr.blocked_app1_err",
            "baseline": ac.FALLBACK,
            "expected": "1",
            "observed": "0",
            "evidence": "negative control",
            "rationale": "negative control",
            "review_trigger": "always",
            "status": "accepted",
        }
        self.assertEqual(run(obs, cat + [stale]).verdict(), "FAIL")

    def test_committed_eventmgr_capture_matches_current_probe_build(self):
        bin_path = TOOLS.parent / "build" / "api-compat-eventmgr-probe" / "ApiCompatEventMgrProbe.bin"
        cap_path = STORE / ac.STORE_DIRS[ac.FALLBACK] / f"{PID}.json"
        if not (bin_path.is_file() and cap_path.is_file()):
            self.skipTest("UNMEASURED: eventmgr probe binary or committed capture absent")
        fork = hashlib.sha256(ac.macbinary_data_fork(bin_path.read_bytes())).hexdigest()
        self.assertEqual(
            ac.load_capture_file(cap_path)["probe"]["probe_sha256"],
            fork,
            "eventmgr probe source changed since the committed live capture; re-run run_eventmgr_live_922.py",
        )


if __name__ == "__main__":
    unittest.main()
