#!/usr/bin/env python3
"""Synthetic contracts for #1516 retained CHRP transition custody packets.

No SheepShaver process, slot, ROM, or guest is launched. Fixtures represent files a future
external collector retains from an already completed slot-owned run.
"""
import importlib.util
import hashlib
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).parents[1]
SPEC = importlib.util.spec_from_file_location("custody", TOOLS / "diagnostics/chrp-transition-custody.py")
CUSTODY = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(CUSTODY)


class ChrpTransitionCustodyTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.run = Path(self.temp.name, "run")
        self.run.mkdir()
        self.before = Path(self.temp.name, "before.json")
        self.after = Path(self.temp.name, "after.json")
        self.terminal = Path(self.temp.name, "terminal.receipt")
        self.assets = {}
        self.source_root = Path(self.temp.name, "source")
        self.source_root.mkdir()
        self.source_root.joinpath("tracked").write_text("fixture source\n")
        for command in (("git", "init", "-q"), ("git", "config", "user.email", "fixture@example.invalid"),
                        ("git", "config", "user.name", "fixture"), ("git", "add", "tracked"),
                        ("git", "commit", "-qm", "fixture")):
            subprocess.run(command, cwd=self.source_root, check=True, timeout=120)
        for name in ("binary", "rom", "elf", "prefs"):
            asset = Path(self.temp.name, name)
            asset.write_text(f"fixture {name}\n")
            self.assets[name] = asset

    def launch(self, mode="on"):
        md5 = lambda name: hashlib.md5(self.assets[name].read_bytes()).hexdigest()
        self.run.joinpath("launch").write_text(
            "dry_run=0\nprofile=fixture\nbinary=" + str(self.assets["binary"]) +
            "\nprefs=" + str(self.assets["prefs"]) + "\ngit_head=" + self.git("rev-parse", "HEAD") +
            "\ngit_dirty=no\nbinary_md5=" + md5("binary") + "\nrom_md5=" + md5("rom") +
            "\nprefs_md5=normalized-fixture-not-raw\nprefs_file_md5=" + md5("prefs") +
            "\nenv=NS_TERM_DUMP=1 NS_USE_JIT=1 NS_CHRP_TRANSITION_RECEIPT=" +
            ("1" if mode == "on" else "0") + "\n")

    def git(self, *args):
        return subprocess.run(("git",) + args, cwd=self.source_root, text=True,
                              stdout=subprocess.PIPE, check=True, timeout=120).stdout.strip()

    def identity(self, path, phase, *, run_dir=None, binary="b" * 64):
        observations = {}
        for name, asset in self.assets.items():
            value = hashlib.sha256(asset.read_bytes()).hexdigest()
            observations[name] = {"path": str(asset), "sha256": value}
        if binary != "b" * 64:
            observations["binary"]["sha256"] = binary
        observations["source"] = {"path": str(self.source_root), "git_head": self.git("rev-parse", "HEAD"),
                                  "tree": self.git("write-tree"), "dirty": "no"}
        path.write_text(json.dumps({"schema": CUSTODY.IDENTITY_SCHEMA, "phase": phase,
                                    "run_dir": run_dir or str(self.run.resolve()),
                                    "observations": observations}))

    def terminal_receipt(self, *, run_dir=None, available=True, forced=False, timed_out=False, exit_status=None):
        if not available:
            self.terminal.write_text("unavailable\n")
            return
        status = 0
        if exit_status is not None:
            status = exit_status
        self.terminal.write_text(
            f"SLOT=0 RUNDIR={run_dir or self.run.resolve()} EXIT={status} TIMED_OUT={1 if timed_out or forced else 0} "
            f"LOG={self.run.resolve() / 'boot.log'} DIAG={self.run.resolve() / 'jit_diag.log'}\n")

    @staticmethod
    def snapshot(name):
        pc = "00f10000" if name == "later" else "0020f078"
        return f"{name}={{pc={pc},msr=00002030,srr0=0020f0b8,srr1=00003000,sdr1=1fe00000,bat=" + ",".join(["00000000"] * 16) + "}"

    @classmethod
    def final(cls, *, rows=16, frozen=1, indices=None, observed=(1, 1, 1, 1, 0), outcome="MATCHED"):
        if indices is None:
            indices = list(range(rows))
        body = " ".join(cls.snapshot(n) for n, seen in zip(("entry", "rfi_pre", "rfi_post", "later"), observed) if seen)
        for i in indices:
            body += f" row{i}={{pc={0x20f0bc + 4 * i:08x},spr={537 - (i // 2) * 2 if i < 8 else 529 - ((i - 8) // 2) * 2},value=00000000,bat=" + ",".join(["00000000"] * 16) + "}"
        return (f"[CHRP-TRANSITION] outcome={outcome} rows={rows} frozen={frozen} "
                f"observed={{entry={observed[0]},rfi_pre={observed[1]},rfi_post={observed[2]},later={observed[3]},out_of_phase={observed[4]}}} {body}")

    @staticmethod
    def relocated_entry(*, outcome="MATCHED", observed=1, duplicate_count=0, unsupported=0):
        if not observed:
            return (f"[CHRP-RELOCATED-ENTRY] outcome={outcome} frozen=1 observed=0 "
                    f"duplicate_count={duplicate_count} unsupported_lane={unsupported} "
                    "first={observed=0} duplicate={observed=0}")
        first = ("first={observed=1,pc=00f10000,lane=LEGACY_NATIVE_JIT,r4=00000100,r9=00000200,"
                 "staging_base=00c00000,expected_pc=00f10000,r4_valid=1,r4_refusal=00000000,"
                 "r4_word0=00000001,r4_page_size=00001000,r9_valid=1,r9_refusal=00000000,"
                 "r9_word0=00c00000,r9_word4=00000001,r9_word8=00000002,r9_magic=486e666f}")
        duplicate = "duplicate={observed=0}" if not duplicate_count else (
            "duplicate={observed=1,pc=00f10000,lane=LEGACY_NATIVE_JIT,r4=00000100,r9=00000200}")
        return (f"[CHRP-RELOCATED-ENTRY] outcome={outcome} frozen=1 observed=1 "
                f"duplicate_count={duplicate_count} unsupported_lane={unsupported} {first} {duplicate}")

    def boot(self, text, *, auto_entry=True):
        if auto_entry and "[CHRP-TRANSITION] state=ARMED" in text and "[CHRP-RELOCATED-ENTRY]" not in text:
            text += self.relocated_entry() + "\n"
        self.run.joinpath("boot.log").write_text(
            f"[S2B-LOADER] placed 2 PT_LOAD from '{self.assets["elf"]}' (family=v02.27 entry=0x20f078 image-top=0x210260, bytes=94144)\n" + text)

    def prepare(self, mode="on"):
        self.launch(mode)
        self.identity(self.before, "pre-launch")
        self.identity(self.after, "post-terminal")
        self.terminal_receipt()

    def validate(self, mode="on"):
        return CUSTODY.validate(self.run, self.terminal, self.before, self.after, mode)

    def assert_incomplete(self, expected, mode="on"):
        with self.assertRaisesRegex(CUSTODY.Incomplete, expected):
            self.validate(mode)

    def test_on_complete_preserves_observed_outcome_without_upgrading_it(self):
        self.prepare()
        self.boot(
            "[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + self.final() + "\n")
        result = self.validate()
        self.assertEqual(result["custody"], "COMPLETE")
        self.assertEqual(result["observed_outcome"], "MATCHED")
        self.assertTrue(result["file_observation_only"])
        self.assertEqual(result["observed_rows"], 16)

    def test_old_primary_renderer_fixture_is_rejected_for_wrong_later_join(self):
        """The pre-#1523 primary renderer has later.pc=0020f078, not relocated 00f10000."""
        self.prepare()
        packet = TOOLS.joinpath("diagnostics", "chrp-transition-renderer-21e0975.fixture").read_text().rstrip("\n")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + packet + "\n")
        self.assert_incomplete("primary later PC")

    def test_primary_partial_fixture_without_later_is_incomplete(self):
        packets = TOOLS.joinpath("diagnostics", "chrp-transition-renderer-21e0975-partial.fixture").read_text().splitlines()
        for packet in packets:
            self.prepare()
            self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + packet + "\n")
            self.assert_incomplete("same-log later")

    def test_diverged_packet_is_still_custody_complete(self):
        self.prepare()
        self.boot(
            "[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + self.final().replace("outcome=MATCHED", "outcome=DIVERGED") + "\n")
        result = self.validate()
        self.assertEqual(result["custody"], "COMPLETE")
        self.assertEqual(result["observed_outcome"], "DIVERGED")

    def test_off_control_requires_its_own_liveness_line(self):
        self.prepare("off")
        self.boot(
            "[CHRP-TRANSITION] state=OFF direct-registers-only\n"
            "[CHRP-TRANSITION] state=OFF later={pc=0020f0fc,msr=00003000,srr0=0020f0b8,srr1=00003000,sdr1=1fe00000}\n")
        result = self.validate("off")
        self.assertEqual(result["custody"], "COMPLETE")
        self.assertEqual(result["observed_outcome"], "OFF_CONTROL")

    def test_missing_or_duplicate_final_packet_is_incomplete(self):
        self.prepare()
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n")
        self.assert_incomplete("exactly one final")

    def test_duplicate_armed_and_unknown_transition_line_fail_closed(self):
        self.prepare()
        self.boot(
            "[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n"
            "[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + self.final() + "\n")
        self.assert_incomplete("exactly one ARMED")
        self.boot(
            "[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
            self.final() + "\n[CHRP-TRANSITION] unrecognized=1\n")
        self.assert_incomplete("unknown CHRP")
        self.boot(
            "[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + self.final() + "\n" + self.final() + "\n")
        self.assert_incomplete("exactly one final")

    def test_malformed_schema_and_noncontiguous_rows_are_incomplete(self):
        self.prepare()
        self.boot(
            "[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + self.final(frozen=0) + "\n")
        self.assert_incomplete("frozen=1")
        self.boot(
            "[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + self.final(rows=2, indices=[0, 2]) + "\n")
        self.assert_incomplete("contiguous")

    def test_primary_packet_requires_later_even_when_frozen_partial(self):
        self.prepare()
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final(rows=0, observed=(1, 0, 0, 0, 0), outcome="INCOMPLETE") + "\n")
        self.assert_incomplete("same-log later")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final(rows=0, observed=(1, 1, 0, 0, 0), outcome="DIVERGED") + "\n")
        self.assert_incomplete("same-log later")

    def test_relocated_entry_audit_is_joined_but_keeps_its_outcome_separate(self):
        self.prepare()
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final(outcome="DIVERGED") + "\n" + self.relocated_entry(outcome="MATCHED") + "\n")
        result = self.validate()
        self.assertEqual((result["observed_outcome"], result["relocated_entry_outcome"]),
                         ("DIVERGED", "MATCHED"))
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final() + "\n" + self.relocated_entry(outcome="DIVERGED", duplicate_count=1) + "\n")
        result = self.validate()
        self.assertEqual((result["observed_outcome"], result["relocated_entry_outcome"]),
                         ("MATCHED", "DIVERGED"))

    def test_frozen_relocated_renderer_fixture_is_accepted(self):
        """Renderer output from NsChrpRelocatedEntryRender at producer 670ee8c8."""
        self.prepare()
        entry = TOOLS.joinpath("diagnostics", "chrp-relocated-entry-renderer-670ee8.fixture").read_text().rstrip("\n")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final() + "\n" + entry + "\n")
        self.assertEqual(self.validate()["relocated_entry_outcome"], "MATCHED")

    def test_frozen_primary_and_relocated_renderer_fixtures_join(self):
        """Both lines are generated by the production renderers at recorder 670ee8c8."""
        self.prepare()
        primary = TOOLS.joinpath("diagnostics", "chrp-transition-primary-renderer-670ee8.fixture").read_text().rstrip("\n")
        entry = TOOLS.joinpath("diagnostics", "chrp-relocated-entry-renderer-670ee8.fixture").read_text().rstrip("\n")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  primary + "\n" + entry + "\n")
        self.assertEqual(self.validate()["custody"], "COMPLETE")

    def test_relocated_entry_missing_absent_duplicate_and_off_are_incomplete(self):
        self.prepare()
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + self.final() + "\n", auto_entry=False)
        self.assert_incomplete("exactly one relocated-entry")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + self.final() + "\n" +
                  self.relocated_entry(observed=0, outcome="INCOMPLETE") + "\n")
        self.assert_incomplete("no authenticated")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + self.final() + "\n" +
                  self.relocated_entry() + "\n" + self.relocated_entry() + "\n")
        self.assert_incomplete("exactly one relocated-entry")
        self.prepare("off")
        self.boot("[CHRP-TRANSITION] state=OFF direct-registers-only\n" +
                  "[CHRP-TRANSITION] state=OFF later={pc=0020f0fc,msr=00003000,srr0=0020f0b8,srr1=00003000,sdr1=1fe00000}\n" +
                  self.relocated_entry() + "\n")
        self.assert_incomplete("OFF: ON", mode="off")

    def test_relocated_entry_pc_schema_and_primary_order_fail_closed(self):
        self.prepare()
        bad_pc = self.relocated_entry().replace("pc=00f10000", "pc=50310000", 1)
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final() + "\n" + bad_pc + "\n")
        self.assert_incomplete("first PC/expected")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final() + "\n[CHRP-RELOCATED-ENTRY] malformed\n")
        self.assert_incomplete("exactly one relocated-entry")
        self.terminal_receipt(timed_out=True)
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n"
                  "[TERM-DUMP] SIGTERM received - draining atexit dumps from safe context\n"
                  "[DUMP-DONE] atexit dumps complete\n" + self.final() + "\n" + self.relocated_entry() + "\n")
        self.assert_incomplete("before TERM-DUMP")

    def test_relocated_entry_refusal_joins_diverged_terminal_and_forged_matched_fails(self):
        self.prepare()
        diverged = self.relocated_entry(outcome="DIVERGED").replace("r4_valid=1,r4_refusal=00000000",
                                                                      "r4_valid=0,r4_refusal=00000008").replace(
            "r4_page_size=00001000", "r4_page_size=00000000")
        refusal = ("[CHRP-RELOCATED-ENTRY] state=REFUSED pc=00f10000 lane=LEGACY_NATIVE_JIT "
                   "r4=00000100 r9=00000200 r4_refusal=00000008 r9_refusal=00000000")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final() + "\n" + refusal + "\n" + diverged + "\n")
        self.assertEqual(self.validate()["relocated_entry_outcome"], "DIVERGED")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final() + "\n" + diverged + "\n")
        self.assert_incomplete("requires exactly one retained refusal")
        forged = self.relocated_entry().replace("duplicate_count=0", "duplicate_count=1").replace(
            "duplicate={observed=0}", "duplicate={observed=1,pc=00f10000,lane=LEGACY_NATIVE_JIT,r4=00000100,r9=00000200}")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final() + "\n" + forged + "\n")
        self.assert_incomplete("MATCHED requires")

    def test_relocated_entry_lane_joins_explicit_resolved_jit_mode(self):
        self.prepare()
        cached = self.relocated_entry().replace("lane=LEGACY_NATIVE_JIT", "lane=CACHED_INTERPRETER")
        launch = self.run / "launch"
        launch.write_text(launch.read_text().replace("NS_USE_JIT=1", "NS_USE_JIT=0"))
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final() + "\n" + cached + "\n")
        self.assertEqual(self.validate()["relocated_entry_expected_lane"], "CACHED_INTERPRETER")
        self.launch()
        self.assert_incomplete("does not join effective NS_USE_JIT")

    def test_relocated_entry_rejects_malformed_effective_jit_and_impossible_refusals(self):
        self.prepare()
        launch = self.run / "launch"
        launch.write_text(launch.read_text().replace("NS_USE_JIT=1", "NS_USE_JIT=0 NS_USE_JIT=garbage"))
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final() + "\n" + self.relocated_entry() + "\n")
        self.assert_incomplete("explicit NS_USE_JIT")
        self.launch()
        launch.write_text(launch.read_text().replace("NS_USE_JIT=1", "NS_USE_JIT=1 NS_USE_JIT="))
        self.assert_incomplete("explicit NS_USE_JIT")
        self.launch()
        impossible = self.relocated_entry().replace("r4_valid=1,r4_refusal=00000000",
                                                     "r4_valid=0,r4_refusal=00000000")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final() + "\n" + impossible + "\n")
        self.assert_incomplete("validity bits must")
        unaligned = self.relocated_entry().replace("r4=00000100", "r4=00000101", 1)
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final() + "\n" + unaligned + "\n")
        self.assert_incomplete("alignment/refusal")
        no_cause = self.relocated_entry(outcome="DIVERGED").replace("r4_valid=1,r4_refusal=00000000",
                                                                       "r4_valid=0,r4_refusal=00000008")
        refusal = ("[CHRP-RELOCATED-ENTRY] state=REFUSED pc=00f10000 lane=LEGACY_NATIVE_JIT "
                   "r4=00000100 r9=00000200 r4_refusal=00000008 r9_refusal=00000000")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final() + "\n" + refusal + "\n" + no_cause + "\n")
        self.assert_incomplete("must equal retained raw semantic causes")
        unread = self.relocated_entry(outcome="DIVERGED").replace("r4=00000100", "r4=00000101", 1).replace(
            "r4_valid=1,r4_refusal=00000000", "r4_valid=0,r4_refusal=00000001")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final() + "\n" + refusal.replace("r4=00000100", "r4=00000101") + "\n" + unread + "\n")
        self.assert_incomplete("address refusal must retain no reads")

    def test_relocated_entry_refusal_must_precede_terminal_audit(self):
        self.prepare()
        diverged = self.relocated_entry(outcome="DIVERGED").replace("r4_valid=1,r4_refusal=00000000",
                                                                      "r4_valid=0,r4_refusal=00000008").replace(
            "r4_page_size=00001000", "r4_page_size=00000000")
        refusal = ("[CHRP-RELOCATED-ENTRY] state=REFUSED pc=00f10000 lane=LEGACY_NATIVE_JIT "
                   "r4=00000100 r9=00000200 r4_refusal=00000008 r9_refusal=00000000")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final() + "\n" + diverged + "\n" + refusal + "\n")
        self.assert_incomplete("refusal must precede")

    def test_out_of_phase_flag_requires_exact_body_and_armed_entry_joins(self):
        self.prepare()
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" +
                  self.final(observed=(1, 1, 1, 1, 1)) + "\n")
        self.assert_incomplete("out_of_phase")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f079 direct-registers-only\n" + self.final() + "\n")
        self.assert_incomplete("does not join ARMED")

    def test_prefs_raw_digest_is_required_and_joins_exact_bytes(self):
        self.prepare()
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + self.final() + "\n")
        launch = self.run / "launch"
        launch.write_text(launch.read_text().replace("prefs_file_md5=", "prefs_file_md5=0", 1))
        self.assert_incomplete("prefs_file_md5 missing or malformed")
        self.launch()
        self.assets["prefs"].write_text("mutated prefs\n")
        # Re-observe the changed bytes so this reaches the launch/identity join instead
        # of failing first on stale JSON observation hashes.
        self.identity(self.before, "pre-launch")
        self.identity(self.after, "post-terminal")
        self.assert_incomplete("prefs bytes do not join launch prefs_file_md5")

    def test_identity_drift_and_forced_terminal_are_incomplete(self):
        self.prepare()
        self.boot(
            "[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + self.final() + "\n")
        self.identity(self.after, "post-terminal", binary="f" * 64)
        self.assert_incomplete("binary SHA-256")
        self.identity(self.after, "post-terminal")
        self.terminal_receipt(forced=True)
        self.assert_incomplete("before TERM-DUMP")

    def test_timeout_requires_zero_drain_and_ordered_dump_completion(self):
        self.prepare()
        self.terminal_receipt(timed_out=True)
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + self.final() +
                  "\n[TERM-DUMP] SIGTERM received - draining atexit dumps from safe context\n"
                  "[DUMP-DONE] atexit dumps complete\n")
        self.assertEqual(self.validate()["custody"], "COMPLETE")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n"
                  "[TERM-DUMP] SIGTERM received - draining atexit dumps from safe context\n" + self.final() +
                  "\n[DUMP-DONE] atexit dumps complete\n")
        self.assert_incomplete("before TERM-DUMP")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + self.final() +
                  "\n[TERM-DUMP] SIGTERM received - draining atexit dumps from safe context\n")
        self.assert_incomplete("DUMP-DONE")
        self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + self.final() +
                  "\n[TERM-DUMP] SIGTERM received - draining atexit dumps from safe context\n"
                  "[DUMP-DONE] atexit dumps complete\n")
        for status in (1, 124, 137):
            with self.subTest(exit_status=status):
                self.terminal_receipt(timed_out=True, exit_status=status)
                self.assert_incomplete("controlled drain EXIT=0")

    def test_timed_out_off_control_requires_later_then_completed_drain(self):
        self.prepare("off")
        self.terminal_receipt(timed_out=True)
        later = "[CHRP-TRANSITION] state=OFF later={pc=0020f0fc,msr=00003000,srr0=0020f0b8,srr1=00003000,sdr1=1fe00000}"
        self.boot("[CHRP-TRANSITION] state=OFF direct-registers-only\n" + later +
                  "\n[TERM-DUMP] SIGTERM received - draining atexit dumps from safe context\n"
                  "[DUMP-DONE] atexit dumps complete\n")
        self.assertEqual(self.validate("off")["custody"], "COMPLETE")
        self.boot("[CHRP-TRANSITION] state=OFF direct-registers-only\n"
                  "[TERM-DUMP] SIGTERM received - draining atexit dumps from safe context\n" + later +
                  "\n[DUMP-DONE] atexit dumps complete\n")
        self.assert_incomplete("before TERM-DUMP", mode="off")

    def test_terminal_and_identity_must_join_exact_run_directory(self):
        self.prepare()
        self.boot(
            "[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + self.final() + "\n")
        self.terminal_receipt(run_dir="/foreign/run")
        self.assert_incomplete("terminal: RUNDIR")
        self.terminal_receipt()
        self.identity(self.after, "post-terminal", run_dir="/foreign/run")
        self.assert_incomplete("identity-post-terminal: run_dir")

    def test_identity_producer_hashes_real_files_and_refuses_dirty_source(self):
        CUSTODY.emit_identity(self.before, "pre-launch", self.run, self.source_root,
                              self.assets["binary"], self.assets["rom"], self.assets["elf"], self.assets["prefs"])
        produced = json.loads(self.before.read_text())
        self.assertEqual(produced["observations"]["binary"]["sha256"],
                         hashlib.sha256(self.assets["binary"].read_bytes()).hexdigest())
        self.source_root.joinpath("tracked").write_text("drift\n")
        with self.assertRaisesRegex(CUSTODY.Incomplete, "clean source"):
            CUSTODY.emit_identity(self.after, "post-terminal", self.run, self.source_root,
                                  self.assets["binary"], self.assets["rom"], self.assets["elf"], self.assets["prefs"])
        subprocess.run(("git", "checkout", "--", "tracked"), cwd=self.source_root, check=True, timeout=60)
        with self.assertRaisesRegex(CUSTODY.Incomplete, "overwrite"):
            CUSTODY.emit_identity(self.before, "pre-launch", self.run, self.source_root,
                                  self.assets["binary"], self.assets["rom"], self.assets["elf"], self.assets["prefs"])

    def test_cli_out_refuses_existing_dangling_and_pending_without_overwrite(self):
        self.prepare(); self.boot("[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n" + self.final() + "\n")
        for name, setup in (("existing", lambda p: p.write_text("original")),
                            ("dangling", lambda p: p.symlink_to("missing-target")),
                            ("pending", lambda p: p.with_name(p.name + ".tmp").write_text("pending"))):
            out = Path(self.temp.name, name + ".json"); setup(out)
            proc = subprocess.run([sys.executable, str(TOOLS / "diagnostics/chrp-transition-custody.py"), "--run-dir", str(self.run), "--terminal", str(self.terminal), "--identity-before", str(self.before), "--identity-after", str(self.after), "--mode", "on", "--out", str(out)], text=True, capture_output=True, timeout=120)
            self.assertEqual(proc.returncode, 3, proc.stderr); self.assertIn("refusing to overwrite", proc.stdout)
            if name == "existing": self.assertEqual(out.read_text(), "original")

    def test_off_rejects_on_packet_and_missing_liveness(self):
        self.prepare("off")
        self.boot("[CHRP-TRANSITION] state=OFF direct-registers-only\n")
        self.assert_incomplete("same-log later", mode="off")
        self.boot(
            "[CHRP-TRANSITION] state=OFF direct-registers-only\n"
            "[CHRP-TRANSITION] state=OFF later={pc=0020f0fc,msr=00003000,srr0=0020f0b8,srr1=00003000,sdr1=1fe00000}\n"
            "[CHRP-TRANSITION] state=ARMED entry=0020f078 direct-registers-only\n")
        self.assert_incomplete("ON ARMED", mode="off")


if __name__ == "__main__":
    unittest.main()
