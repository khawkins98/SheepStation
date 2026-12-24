#!/usr/bin/env python3
"""Executable contract tests for the versioned NanoKernel/DR seam catalogue."""

import copy
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

TOOLS_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = TOOLS_DIR.parent.parent
for _sub in (TOOLS_DIR, TOOLS_DIR / "diagnostics"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))

import nk_dr_seam_manifest as subject


class NkDrSeamManifestTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.manifest = subject.load_json_strict(subject.DEFAULT_MANIFEST)
        cls.oracle = subject.load_json_strict(subject.DEFAULT_ORACLE)

    def manifest_copy(self):
        return copy.deepcopy(self.manifest)

    def oracle_copy(self):
        return copy.deepcopy(self.oracle)

    def test_committed_catalogue_and_oracle_are_non_vacuous(self):
        manifest_summary = subject.validate_manifest(self.manifest)
        oracle_summary = subject.validate_oracle_fixture(
            self.oracle, self.manifest)
        self.assertEqual(manifest_summary["adapter_count"], 74)
        self.assertEqual(manifest_summary["family_count"], 14)
        self.assertEqual(manifest_summary["reject_family_count"], 10)
        self.assertEqual(oracle_summary, {
            "scenarios": 11,
            "relationships": 112,
            "events": 68,
        })

    def test_every_versioned_adapter_tuple_is_pinned(self):
        expected_events = {
            "dr.fetch.halfword": ("ppc", "0x68067ce4", "ab780000"),
            "dr.dispatch.branch": ("ppc", "0x68067d00", "4ca80020"),
            "rom.ordinary-call.producer": ("m68k", "0x50066592", "4e90"),
            "dr.call.target-word-0": ("ppc", "0x68067e10", "ab630000"),
            "dr.call.target-word-1": ("ppc", "0x68067e24", "ab630002"),
            "dr.call.return-push": ("ppc", "0x68067e28", "9701fffc"),
            "dr.call.producer-effect": ("ppc", "0x68067e0c", "3b180002"),
            "dr.call.target-high-insert": ("ppc", "0x68067e14", "507da2d6"),
            "dr.call.target-low-insert": ("ppc", "0x68067e18", "537d1b78"),
            "dr.call.target-ctr-install": ("ppc", "0x68067e1c", "7ee903a6"),
            "dr.call.target-lr-install": ("ppc", "0x68067e20", "7fa803a6"),
            "dr.call.push-successor": ("ppc", "0x68067e2c", "3b030002"),
            "rom.ordinary-call.continuation": (
                "m68k", "0x50066594", "486effee"),
            "context.save-r1": ("ppc", "0x6806e190", "9023010c"),
            "context.save-r1-successor": ("ppc", "0x6806e194", "98030000"),
            "context.restore-r1": ("ppc", "0x6806e1a0", "8023010c"),
            "context.restore-r1-successor": ("ppc", "0x6806e1a4", "807f0710"),
            "dr.exception.bank-save": ("ppc", "0x6806d7b0", "903f0048"),
            "dr.exception.bank-load": ("ppc", "0x6806d7b4", "803f004c"),
            "dr.exception.frame-start": ("ppc", "0x6806d7cc", "b481fff8"),
            "dr.exception.saved-pc-store": (
                "ppc", "0x6806d7d0", "93010002"),
            "dr.exception.handler-target-load": (
                "ppc", "0x6806d7d8", "7f1c382e"),
            "dr.exception.frame-vector-store": (
                "ppc", "0x6806d7dc", "b0c10006"),
            "dr.exception.entry-successor": (
                "ppc", "0x6806d7e4", "7f001120"),
            "dr.exception.vector-select": ("ppc", "0x6806d7d4", "54c7053a"),
            "dr.exception.handler-first-fetch": (
                "ppc", "0x6806d7e0", "ab780000"),
            "dr.rte.format-word-read": ("ppc", "0x6806c68c", "a0810006"),
            "dr.rte.format-table-base": ("ppc", "0x6806c690", "7fe5fb78"),
            "dr.rte.format-table-select": ("ppc", "0x6806c694", "5085b6ba"),
            "dr.rte.format-helper-load": ("ppc", "0x6806c698", "80a50830"),
            "dr.rte.sr-word-read": ("ppc", "0x6806c69c", "a0810000"),
            "dr.rte.helper-install": ("ppc", "0x6806c6a0", "7ca803a6"),
            "dr.rte.saved-target-read": ("ppc", "0x6806c6a4", "80610002"),
            "dr.rte.resumed-first-fetch": ("ppc", "0x6806c6b8", "ab630000"),
            "dr.rte.helper-call": ("ppc", "0x6806c6a8", "4e800021"),
            "dr.rte.frame-add4": ("ppc", "0x6806c6ac", "38210004"),
            "dr.rte.frame-add8": ("ppc", "0x6806c6b0", "38210008"),
            "dr.rte.sr-call": ("ppc", "0x6806c6b4", "4bfffd39"),
            "dr.rte.sr-load": ("ppc", "0x6806c3ec", "80ff0818"),
            "dr.rte.sr-decode": ("ppc", "0x6806c3f0", "5486d884"),
            "dr.rte.sr-ctr-install": ("ppc", "0x6806c3f4", "7ce903a6"),
            "dr.rte.sr-no-change": ("ppc", "0x6806c490", "4d9e0020"),
            "dr.rte.entry-successor": ("ppc", "0x6806c6bc", "7c781b78"),
            "dr.fe01.frame-add8": ("ppc", "0x6806e6cc", "38210008"),
            "dr.fe01.shared-tail-branch": ("ppc", "0x6806e6d0", "48000040"),
            "rom.inner-call.producer": ("m68k", "0x50008b30", "4e90"),
            "rom.inner-call.target-prefix": (
                "m68k", "0x50092060", "4e56ffe8"),
            "dr.activation.saved-target-read": (
                "ppc", "0x680688bc", "83160004"),
            "dr.activation.stack-replacement": (
                "ppc", "0x680688c0", "38360008"),
            "dr.activation.resumed-first-fetch": (
                "ppc", "0x680688c4", "ab780000"),
            "dr.activation.first-fetch-successor": (
                "ppc", "0x680688c8", "531da2d6"),
            "rom.mixedmode.producer": ("m68k", "0x5000e4f0", "4e90"),
            "rom.mixedmode.continuation": (
                "m68k", "0x5000e4f2", "4cdf0801"),
            "rom.activation-pc-jsr.source-a": (
                "m68k", "0x5004219c", "4ebaff22"),
            "rom.activation-pc-jsr.continuation-a": (
                "m68k", "0x500421a0", "1e00"),
            "rom.activation-pc-jsr.source-b": (
                "m68k", "0x50042a2a", "4ebaf694"),
            "rom.activation-pc-jsr.continuation-b": (
                "m68k", "0x50042a2e", "4a00"),
            "rom.activation-pc-jsr.target-prefix": (
                "m68k", "0x500420c0", "4e56000048e70700"),
            "dr.activation-pc-jsr.cursor-update": (
                "ppc", "0x68067d70", "3b180002"),
            "rom.startinit-bsr.producer": (
                "m68k", "0x5000011a", "61000508"),
            "rom.startinit-bsr.continuation": (
                "m68k", "0x5000011e", "610002d2"),
            "dr.startinit-bsr.return-push": (
                "ppc", "0x68067d74", "9701fffc"),
            "dr.startinit-bsr.push-successor": (
                "ppc", "0x68067d78", "7f78daee"),
            "dr.startinit-bsr.relocation-load": (
                "ppc", "0x680972f8", "80210000"),
            "dr.startinit-bsr.relocation-store": (
                "ppc", "0x680613f4", "9481fffc"),
            "dr.aline.continuation-cursor-read": (
                "ppc", "0x680616cc", "acd80002"),
            "dr.aline.continuation-slot-store": (
                "ppc", "0x680616d0", "7c81d92e"),
            "dr.aline.continuation-slot-successor": (
                "ppc", "0x680616d4", "50dd1b78"),
            "dr.aline.rts-first-fetch": (
                "ppc", "0x68067da0", "ab780000"),
            "dr.aline.rts-fetch-successor": (
                "ppc", "0x68067da4", "531da2d6"),
            "dr.aline.rts-frame-add4": (
                "ppc", "0x68067db8", "38210004"),
            "dr.aline.rts-tail-successor": (
                "ppc", "0x68067dbc", "4d850420"),
            "dr.startinit-bsr.rts-target-read": (
                "ppc", "0x680a73a8", "83010000"),
            "dr.startinit-bsr.rts-successor": (
                "ppc", "0x680a73ac", "4bfc09f4"),
        }
        actual_events = {
            event["id"]: (
                event["adapter_key"]["execution_world"],
                event["adapter_key"]["pc"],
                event["adapter_key"]["opcode_be"],
            )
            for event in self.manifest["events"]
        }
        self.assertEqual(actual_events, expected_events)

        expected_rejects = {
            # The DR pushes a 68k return address at six sites. The exact
            # ordinary-JSR and StartInit-BSR populations are admitted; the
            # remaining four stay explicitly rejected.
            "unlisted-call-push-forms": {
                ("ppc", "0x68067d24", "9701fffc"),
                ("ppc", "0x68067e54", "9701fffc"),
                ("ppc", "0x68067e88", "9701fffc"),
                ("ppc", "0x680684a8", "9701fffc"),
            },
            # #1086: A-line traps push the return address via r4, invisible to an
            # r24-keyed push detector. Recorded, not admitted.
            "atrap-push-forms": {
                ("ppc", "0x68069758", "9481fffc"),
                ("ppc", "0x68069560", "9481fffc"),
                ("ppc", "0x68069634", "90810018"),
                ("ppc", "0x680696b8", "9081001c"),
            },
            # #1088: self/b00 are common EDP initialization. They remain live
            # in the measured interpreter-only run and prove no allocator.
            "dr-common-edp-init-observation": {
                ("ppc", "0x6806e92c", "907f0194"),
                ("ppc", "0x6806dbec", "909f0b00"),
            },
            # b08/b0c/b20/b2c are the separate cache-allocator path. These
            # too remain evidence-only until a sealed live ownership witness.
            "dr-cache-allocator-observation": {
                ("ppc", "0x680781d8", "909f0b08"),
                ("ppc", "0x68078248", "909f0b0c"),
                ("ppc", "0x68077a98", "907f0b20"),
                ("ppc", "0x6807013c", "909f0b2c"),
                ("ppc", "0x68077d8c", "93df0b20"),
            },
            # #1088: the lazy linker authenticates one rewritten site, r3-4.
            # Neither repeated sites nor their min/max prove an allocation.
            "dr-cache-linker": {
                ("ppc", "0x680778c0", "90c3fffc"),
            },
            "rtd-rtr": {
                ("ppc", "0x68067de0", "a8d80000"),
                ("ppc", "0x68067ea0", "87010002"),
            },
            "context-save-restore": {
                ("ppc", "0x6806e14c", "9305003c"),
                ("ppc", "0x6806e150", "90050040"),
                ("ppc", "0x6806e154", "91050000"),
                ("ppc", "0x6806e198", "3c800020"),
                ("ppc", "0x6806e19c", "408a0729"),
                ("ppc", "0x6806e8c4", "0fff0001"),
                ("ppc", "0x6806e1f0", "40960018"),
                ("ppc", "0x6806e25c", "9305003c"),
                ("ppc", "0x6806e260", "90850040"),
                ("ppc", "0x6806e274", "4bfffee0"),
                ("ppc", "0x6806e1f4", "8305003c"),
                ("ppc", "0x6806e1f8", "57390566"),
                ("ppc", "0x6806e200", "ab780000"),
                ("ppc", "0x6806e204", "4bffebd4"),
                ("ppc", "0x6806e228", "8305003c"),
                ("ppc", "0x6806e22c", "4fde9342"),
                ("ppc", "0x6806e240", "419e0061"),
                ("ppc", "0x6806e244", "38210100"),
            },
            "fe01-native-return": {
                ("ppc", "0x6806dedc", "83050008"),
                ("ppc", "0x6806dee8", "ab780000"),
            },
            "fc10-fc11-restore": {
                ("ppc", "0x680fe088", "83010014"),
                ("ppc", "0x680696e0", "ab780000"),
            },
            "other-pc-replacement": {
                ("ppc", "0x68069874", "83030000"),
                ("ppc", "0x6806987c", "ab780000"),
            },
        }
        actual_rejects = {}
        for rejection in self.manifest["explicit_rejects"]:
            actual_rejects[rejection["family"]] = {
                (
                    item["adapter_key"]["execution_world"],
                    item["adapter_key"]["pc"],
                    item["adapter_key"]["opcode_be"],
                )
                for item in rejection["known_adapters"]
            }
        self.assertEqual(actual_rejects, expected_rejects)

    def test_context_save_restore_reject_preserves_exact_cyclic_grammar(self):
        rejection = next(
            item for item in self.manifest["explicit_rejects"]
            if item["family"] == "context-save-restore")
        rows = {}
        for item in rejection["known_adapters"]:
            rows.setdefault(item["adapter_key"]["pc"], []).append(
                (item["adapter_key"]["opcode_be"], item["mnemonic"]))

        def only(pc):
            self.assertEqual(len(rows[pc]), 1)
            return rows[pc][0]

        # Primary save reaches the already-admitted e190/e194 compound and the
        # exact linked native call.  Those admitted tuples are deliberately not
        # duplicated in this reject table.
        self.assertEqual(only("0x6806e14c")[0], "9305003c")
        self.assertEqual(only("0x6806e150")[0], "90050040")
        self.assertEqual(only("0x6806e19c")[0], "408a0729")
        # The real arena has one identity. Static and mirror mutations are
        # retained in the prose because this schema permits DR-relocated keys,
        # not falsely relabelled ROM-mirror addresses.
        self.assertEqual(rows["0x6806e8c4"], [
            ("0fff0001", "real-Trampoline live arena identity: twui r31,1 (KCall#1 RunAlternateContext)"),
        ])

        # Only e200/e204 is a first-fetch commit.  E228 instead cycles through
        # e25c and the e274 join back to the common save tail.
        self.assertIn("terminal target read", only("0x6806e1f4")[1])
        self.assertIn("first fetch", only("0x6806e200")[1])
        self.assertIn("first-fetch successor", only("0x6806e204")[1])
        self.assertIn("not retirement", only("0x6806e228")[1])
        self.assertIn("redispatch save", only("0x6806e25c")[1])
        self.assertIn("0x6806e154", only("0x6806e274")[1])

        contract = rejection["reason"] + " " + rejection["missing_proof"]
        self.assertIn("zero-or-more redispatch cycle", contract)
        self.assertIn("e228 may never retire", contract)
        self.assertIn("portable-oracle relation is unavailable", contract)
        self.assertIn(
            "50429d80:7c2903a6, 50429d84:80202804, 50429d88:3c0068ff, "
            "50429d8c:6000f000, 50429d90:9001065c, 50429d94:7c2902a6, "
            "50429d98:48045c68",
            contract,
        )
        self.assertIn("5046fa00 stub at opcode 7c2903a6", contract)
        self.assertIn(
            "W2 rev 3.1 slot-1 block in SheepShaver/src/rom_patches.cpp",
            contract,
        )
        self.assertIn("do not claim that a patched route is the immutable-ROM identity", contract)
        self.assertIn("runtime authority", contract)
        self.assertIn("PROGRAM srr0=6806e8c4 word=0fff0001", contract)
        self.assertIn("879893 visits", contract)
        self.assertIn("no visits to either mirror branch target", contract)
        self.assertIn("bypassed when the real Trampoline owns entry-vector synthesis", contract)
        self.assertIn("static 5036e8c4", contract)
        self.assertIn("copied mirror 5046e8c4", contract)
        self.assertIn("rewriting 5046e8c4 to 4bfbb4bc", contract)
        self.assertIn("rather than forged into dr-relocated adapter keys", contract)

    def test_retained_evidence_hashes_are_pinned(self):
        artifact = self.manifest["evidence_artifact"]
        self.assertEqual(
            artifact["md5"], "d1a267a91993bf2c27fac1ca91ad5974")
        self.assertEqual(
            artifact["sha256"],
            "d0093cd46c0bc5ec8cee62fb84fbfd4ef15e649d3b62fe03ea2be74cd58fcf13",
        )
        sources = {
            source["id"]: source["sha256"]
            for source in self.manifest["evidence_sources"]
        }
        self.assertEqual(
            sources["qemu-mixedmode-htab"],
            "3877df710e2bd0b61bf5a946b7a29d6a59fb989c1170e6be7b953f7e280b7444",
        )
        self.assertEqual(
            sources["qemu-balanced-call-return"],
            "50deb7895a9c43fcd2f780ac597fba6145342c4bd13c3a16bc2e7f779a3cebc3",
        )
        self.assertEqual(
            sources["rom901-runtime-source"],
            "0bc7a4a443a4780c4e9f13561301d881770e036684a8bb55dfdc1cd7546d59d8",
        )

    def test_startinit_bsr_source_bytes_and_live_only_limit_are_pinned(self):
        producer = next(
            event for event in self.manifest["events"]
            if event["id"] == "rom.startinit-bsr.producer")
        continuation = next(
            event for event in self.manifest["events"]
            if event["id"] == "rom.startinit-bsr.continuation")
        self.assertEqual(producer["adapter_key"]["opcode_be"], "61000508")
        self.assertEqual(continuation["adapter_key"]["opcode_be"], "610002d2")
        self.assertEqual(producer["evidence"]["portable_oracle"], "unavailable")

        scenario = next(
            item for item in self.oracle["scenarios"]
            if item["id"] == "startinit-bsr-relocated-return")
        self.assertNotIn("qemu-mixedmode-htab", scenario["evidence_refs"])
        self.assertNotIn("qemu-balanced-call-return", scenario["evidence_refs"])
        signature = next(
            event for event in scenario["events"]
            if event["alias"] == "bsr-producer")
        self.assertEqual(
            signature["attributes"]["source_signature_be"],
            "61000508610002d2",
        )

        identity = copy.deepcopy(self.manifest["runtime_admission"])
        self.assertEqual(subject.match_adapter(
            self.manifest, identity, "ppc", "0x68067d74", "9701fffc"),
            "dr.startinit-bsr.return-push")
        self.assertIsNone(subject.match_adapter(
            self.manifest, identity, "ppc", "0x68067d74", "9701fffd"))

    def test_startinit_bsr_partial_or_misordered_lifecycle_rejects(self):
        oracle = self.oracle_copy()
        scenario = next(
            item for item in oracle["scenarios"]
            if item["id"] == "startinit-bsr-relocated-return")
        successor = next(
            event for event in scenario["events"]
            if event["alias"] == "push-successor")
        successor["ordinal"] = 0
        with self.assertRaisesRegex(subject.ManifestError, "consumer-before-producer"):
            subject.validate_oracle_fixture(oracle, self.manifest)

        oracle = self.oracle_copy()
        scenario = next(
            item for item in oracle["scenarios"]
            if item["id"] == "startinit-bsr-relocated-return")
        scenario["events"] = [
            event for event in scenario["events"]
            if event["alias"] != "rts-successor"
        ]
        with self.assertRaisesRegex(subject.ManifestError, "unknown alias"):
            subject.validate_oracle_fixture(oracle, self.manifest)

    def test_exact_ordinary_jsr_compounds_and_live_only_return_are_pinned(self):
        expected = {
            "dr.call.producer-effect": ("0x68067e0c", "3b180002"),
            "dr.call.target-high-insert": ("0x68067e14", "507da2d6"),
            "dr.call.target-low-insert": ("0x68067e18", "537d1b78"),
            "dr.call.target-ctr-install": ("0x68067e1c", "7ee903a6"),
            "dr.call.target-lr-install": ("0x68067e20", "7fa803a6"),
            "dr.call.push-successor": ("0x68067e2c", "3b030002"),
        }
        actual = {
            event["id"]: (
                event["adapter_key"]["pc"], event["adapter_key"]["opcode_be"])
            for event in self.manifest["events"] if event["id"] in expected
        }
        self.assertEqual(actual, expected)

        scenario = next(
            item for item in self.oracle["scenarios"]
            if item["id"] == "ordinary-jsr-balanced")
        self.assertNotIn("qemu-mixedmode-htab", scenario["evidence_refs"])
        self.assertNotIn("qemu-balanced-call-return", scenario["evidence_refs"])
        self.assertEqual(
            [event["alias"] for event in scenario["events"]][-4:],
            ["push-successor", "rts-target-read", "rts-successor",
             "resumed-continuation"],
        )

        oracle = self.oracle_copy()
        scenario = next(
            item for item in oracle["scenarios"]
            if item["id"] == "ordinary-jsr-balanced")
        event = next(
            item for item in scenario["events"]
            if item["alias"] == "push-successor")
        event["attributes"]["continuation_ref"] = "wrong-continuation"
        with self.assertRaisesRegex(subject.ManifestError, "attribute mismatch"):
            subject.validate_oracle_fixture(oracle, self.manifest)

    def test_banked_exception_saved_pc_is_entry_only(self):
        event = next(
            item for item in self.manifest["events"]
            if item["id"] == "dr.exception.saved-pc-store")
        self.assertEqual(
            (event["adapter_key"]["pc"], event["adapter_key"]["opcode_be"]),
            ("0x6806d7d0", "93010002"),
        )
        self.assertEqual(event["evidence"]["portable_oracle"], "unavailable")

        scenario = next(
            item for item in self.oracle["scenarios"]
            if item["id"] == "exception-entry-rte")
        aliases = [item["alias"] for item in scenario["events"]]
        self.assertEqual(aliases[2:9], [
            "frame-start", "saved-pc-store", "vector-select",
            "handler-target-load", "frame-vector-store",
            "handler-first-fetch", "entry-successor",
        ])
        # The saved-PC producer is related to its entry frame, but deliberately
        # not promoted into an RTE producer/consumer equality in this step.
        serialized_relations = json.dumps(scenario["relationships"])
        self.assertNotIn(
            '"event": "saved-pc-store", "attribute": "continuation_ref"',
            serialized_relations,
        )

        identity = copy.deepcopy(self.manifest["runtime_admission"])
        self.assertIsNone(subject.match_adapter(
            self.manifest, identity, "ppc", "0x6806d7d0", "93010003"))

    def test_cli_reports_the_exact_executed_relationship_count(self):
        result = subprocess.run(
            [sys.executable, str(TOOLS_DIR / "diagnostics/nk_dr_seam_manifest.py")],
            capture_output=True,
            text=True,
            check=False, timeout=120,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("PASS nk-dr-seam-manifest", result.stdout)
        self.assertIn("adapters=74", result.stdout)
        self.assertIn("relationships=112", result.stdout)

    def test_activation_pc_relative_jsr_relation_is_exact_and_oracle_unavailable(self):
        family = next(item for item in self.manifest["families"]
                      if item["id"] == "activation-pc-relative-jsr-owner")
        ids = family["event_ids"]
        self.assertEqual(ids[:6], [
            "rom.activation-pc-jsr.source-a",
            "rom.activation-pc-jsr.continuation-a",
            "rom.activation-pc-jsr.source-b",
            "rom.activation-pc-jsr.continuation-b",
            "rom.activation-pc-jsr.target-prefix",
            "dr.activation-pc-jsr.cursor-update",
        ])
        self.assertIn("dr.startinit-bsr.return-push", ids)
        self.assertIn("dr.startinit-bsr.push-successor", ids)
        events = {item["id"]: item for item in self.manifest["events"]}
        exact_ids = ids[:6]
        for event_id in exact_ids:
            self.assertEqual(
                events[event_id]["evidence"]["portable_oracle"],
                "unavailable")
        oracle_ids = {
            event["event_id"]
            for scenario in self.oracle["scenarios"]
            for event in scenario["events"]
        }
        self.assertTrue(set(exact_ids).isdisjoint(oracle_ids))

        identity = copy.deepcopy(self.manifest["runtime_admission"])
        self.assertIsNone(subject.match_adapter(
            self.manifest, identity, "m68k", "0x5004219c", "4ebaff20"))
        self.assertIsNone(subject.match_adapter(
            self.manifest, identity, "m68k", "0x500421a0", "4a00"))
        self.assertIsNone(subject.match_adapter(
            self.manifest, identity, "m68k", "0x50043000", "4ebaff22"))

    def test_activation_pc_relative_jsr_runtime_allowlist_matches_manifest(self):
        events = {item["id"]: item for item in self.manifest["events"]}
        variants = []
        for suffix in ("a", "b"):
            source = events[f"rom.activation-pc-jsr.source-{suffix}"]
            continuation = events[
                f"rom.activation-pc-jsr.continuation-{suffix}"]
            leader = int(source["adapter_key"]["pc"], 16)
            self.assertEqual(int(continuation["adapter_key"]["pc"], 16),
                             leader + 4)
            variants.append(leader + 2)

        observer = (REPO_ROOT / "SheepShaver" / "src" / "machine" /
                    "nk_dr_boundary_observer.cpp").read_text()
        body = re.search(
            r"bool pc_relative_jsr_variant\(uint32_t producer\)\s*\{(.*?)\n\}",
            observer, re.S)
        self.assertIsNotNone(body)
        literals = {
            int(value, 16)
            for value in re.findall(r"0x([0-9a-fA-F]+)u", body.group(1))
        }
        self.assertEqual(literals, set(variants))

    def test_inherited_exception_relation_never_uses_numeric_r1_as_authority(self):
        relation = next(
            item for item in self.manifest["families"]
            if item["id"] == "exception-inherited-current-bank")
        self.assertEqual(relation["status"], "conditional-admit")
        self.assertEqual(relation["event_ids"][0], "dr.exception.frame-start")
        self.assertNotIn("dr.exception.bank-save", relation["event_ids"])
        contract = " ".join(
            relation["context_requirements"] + [relation["claim_limit"]])
        self.assertIn("pre-operation d7cc", contract)
        self.assertIn("Numeric r1", contract)
        self.assertIn("StackRef", contract)

    def test_runtime_identity_is_the_existing_v0227_admission_row(self):
        header = (REPO_ROOT / "SheepShaver/src/include/trampoline_loader.h").read_text()
        identity = self.manifest["runtime_admission"]

        def macro(name):
            match = re.search(
                rf"^#define\s+{name}\s+(?:0x)?([0-9a-f]+)(?:u|ULL)?",
                header,
                re.MULTILINE | re.IGNORECASE,
            )
            self.assertIsNotNone(match, name)
            return match.group(1).lower()

        def string_macro(name):
            match = re.search(
                rf'^#define\s+{name}\s+"([0-9a-f]+)"',
                header,
                re.MULTILINE,
            )
            self.assertIsNotNone(match, name)
            return match.group(1)

        self.assertEqual(
            identity["source_container_md5"],
            string_macro("TRAMP_ROM_CONTAINER_MD5_V0227"),
        )
        self.assertEqual(
            identity["decoded_rom_sha256"],
            string_macro("TRAMP_ROM_DECODED_SHA256_V0227"),
        )
        self.assertEqual(
            identity["decoded_header_checksum"][2:],
            macro("TRAMP_ROM_CHECKSUM_V0227"),
        )
        self.assertEqual(
            identity["trampoline_fnv1a64"],
            macro("TRAMP_ASSET_FNV1A64_V0227"),
        )
        self.assertEqual(
            identity["post_plan_mirror_fnv1a64"],
            macro("TRAMP_MIRROR_FNV1A64_V0227"),
        )
        self.assertEqual(
            identity["trampoline_size_bytes"],
            int(macro("TRAMP_ASSET_SIZE_V0227")),
        )

    def test_lookup_requires_exact_identity_world_pc_and_opcode(self):
        identity = copy.deepcopy(self.manifest["runtime_admission"])
        self.assertEqual(
            subject.match_adapter(
                self.manifest, identity, "ppc", "0x68067e10", "ab630000"),
            "dr.call.target-word-0",
        )
        wrong_identity = copy.deepcopy(identity)
        wrong_identity["decoded_rom_sha256"] = "0" * 64
        self.assertIsNone(subject.match_adapter(
            self.manifest, wrong_identity, "ppc", "0x68067e10", "ab630000"))
        self.assertIsNone(subject.match_adapter(
            self.manifest, identity, "ppc", "0x68067e10", "ab630001"))
        self.assertIsNone(subject.match_adapter(
            self.manifest, identity, "m68k", "0x68067e10", "ab630000"))

    def test_lookup_result_is_semantic_event_only(self):
        result = subject.match_adapter(
            self.manifest,
            self.manifest["runtime_admission"],
            "ppc",
            "0x68067e28",
            "9701fffc",
        )
        self.assertIsInstance(result, str)
        self.assertEqual(result, "dr.call.return-push")
        serialized = json.dumps(self.manifest)
        for forbidden in (
                '"realm"', '"route"', '"domain"', '"backing"',
                '"physical"', '"effective"', '"host_pointer"'):
            self.assertNotIn(forbidden, serialized)

    def test_unknown_or_realm_authority_field_rejects(self):
        manifest = self.manifest_copy()
        manifest["events"][0]["realm"] = "Effective"
        with self.assertRaisesRegex(subject.ManifestError, "realm authority"):
            subject.validate_manifest(manifest)

        manifest = self.manifest_copy()
        manifest["events"][0]["future_field"] = True
        with self.assertRaisesRegex(subject.ManifestError, "unknown="):
            subject.validate_manifest(manifest)

    def test_truncated_hash_rejects(self):
        manifest = self.manifest_copy()
        manifest["runtime_admission"]["decoded_rom_sha256"] = "abcd"
        with self.assertRaisesRegex(subject.ManifestError, "full lowercase sha256"):
            subject.validate_manifest(manifest)

    def test_json_booleans_do_not_pass_integer_fields(self):
        for target, field in (
                ("manifest", "schema_version"),
                ("manifest", "adapter_version"),
                ("runtime", "trampoline_size_bytes")):
            manifest = self.manifest_copy()
            if target == "runtime":
                manifest["runtime_admission"][field] = True
            else:
                manifest[field] = True
            with self.subTest(target=target, field=field):
                with self.assertRaisesRegex(subject.ManifestError,
                                           "expected integer"):
                    subject.validate_manifest(manifest)

        oracle = self.oracle_copy()
        oracle["schema_version"] = True
        with self.assertRaisesRegex(subject.ManifestError, "expected integer"):
            subject.validate_oracle_fixture(oracle, self.manifest)

        oracle = self.oracle_copy()
        oracle["scenarios"][0]["events"][0]["ordinal"] = False
        with self.assertRaisesRegex(subject.ManifestError, "expected integer"):
            subject.validate_oracle_fixture(oracle, self.manifest)

        oracle = self.oracle_copy()
        event = next(
            item for item in oracle["scenarios"][1]["events"]
            if item["alias"] == "target-word-0")
        event["attributes"]["word_offset"] = False
        with self.assertRaisesRegex(subject.ManifestError, "expected integer"):
            subject.validate_oracle_fixture(oracle, self.manifest)

    def test_adapter_layout_is_version_pinned_but_not_runtime_identity(self):
        self.assertNotIn("dr_relocation_delta",
                         self.manifest["runtime_admission"])
        manifest = self.manifest_copy()
        manifest["adapter_layout"]["dr_relocation_delta"] = "0x00000000"
        with self.assertRaisesRegex(subject.ManifestError, "0x17d00000"):
            subject.validate_manifest(manifest)

    def test_pc_range_or_opcode_wildcard_rejects(self):
        manifest = self.manifest_copy()
        manifest["events"][0]["adapter_key"]["pc"] = "0x68067ce4..0x68067d00"
        with self.assertRaisesRegex(subject.ManifestError, "canonical 32-bit PC"):
            subject.validate_manifest(manifest)

        manifest = self.manifest_copy()
        manifest["events"][0]["adapter_key"]["opcode_be"] = "ab63????"
        with self.assertRaisesRegex(subject.ManifestError, "exact big-endian"):
            subject.validate_manifest(manifest)

        manifest = self.manifest_copy()
        manifest["events"][0]["adapter_key"]["opcode_be"] = "ab78"
        with self.assertRaisesRegex(subject.ManifestError,
                                   "PPC instructions require 4 bytes"):
            subject.validate_manifest(manifest)

    def test_evidence_status_requires_the_corresponding_source_scope(self):
        manifest = self.manifest_copy()
        manifest["events"][0]["evidence_refs"] = ["research-1006"]
        with self.assertRaisesRegex(subject.ManifestError,
                                   "static verification requires"):
            subject.validate_manifest(manifest)

        manifest = self.manifest_copy()
        manifest["events"][0]["evidence_refs"] = ["rom901-disassembly"]
        with self.assertRaisesRegex(subject.ManifestError,
                                   "live verification requires"):
            subject.validate_manifest(manifest)

        manifest = self.manifest_copy()
        mixedmode = next(
            event for event in manifest["events"]
            if event["id"] == "rom.mixedmode.producer")
        mixedmode["evidence_refs"] = [
            "rom901-disassembly", "research-1006"
        ]
        with self.assertRaisesRegex(subject.ManifestError,
                                   "portable verification requires"):
            subject.validate_manifest(manifest)

        manifest = self.manifest_copy()
        manifest["evidence_artifact"]["sha256"] = "1" * 64
        with self.assertRaisesRegex(subject.ManifestError,
                                   "no static source carries its digest"):
            subject.validate_manifest(manifest)

    def test_duplicate_event_id_or_adapter_tuple_rejects(self):
        manifest = self.manifest_copy()
        manifest["events"][1]["id"] = manifest["events"][0]["id"]
        with self.assertRaisesRegex(subject.ManifestError, "duplicate"):
            subject.validate_manifest(manifest)

        manifest = self.manifest_copy()
        manifest["events"][1]["adapter_key"] = copy.deepcopy(
            manifest["events"][0]["adapter_key"])
        with self.assertRaisesRegex(subject.ManifestError, "duplicate exact tuple"):
            subject.validate_manifest(manifest)

    def test_wrong_execution_world_rejects(self):
        manifest = self.manifest_copy()
        manifest["events"][0]["adapter_key"]["execution_world"] = "host"
        with self.assertRaisesRegex(subject.ManifestError, "unsupported"):
            subject.validate_manifest(manifest)

    def test_missing_mandatory_reject_family_rejects(self):
        manifest = self.manifest_copy()
        manifest["explicit_rejects"] = [
            item for item in manifest["explicit_rejects"]
            if item["family"] != "context-save-restore"
        ]
        with self.assertRaisesRegex(subject.ManifestError, "missing.*context-save-restore"):
            subject.validate_manifest(manifest)

    def test_admitted_event_without_family_rejects(self):
        manifest = self.manifest_copy()
        event_id = "dr.fetch.halfword"
        for family in manifest["families"]:
            family["event_ids"] = [
                value for value in family["event_ids"] if value != event_id
            ]
        with self.assertRaisesRegex(subject.ManifestError, "unowned events"):
            subject.validate_manifest(manifest)

    def test_oracle_unknown_event_or_alias_rejects(self):
        oracle = self.oracle_copy()
        oracle["scenarios"][0]["events"][0]["event_id"] = "invented.event"
        with self.assertRaisesRegex(subject.ManifestError, "unknown invented.event"):
            subject.validate_oracle_fixture(oracle, self.manifest)

    def test_oracle_evidence_references_must_resolve_and_support_events(self):
        oracle = self.oracle_copy()
        oracle["scenarios"][0]["evidence_refs"] = ["missing-source"]
        with self.assertRaisesRegex(subject.ManifestError, "unknown missing-source"):
            subject.validate_oracle_fixture(oracle, self.manifest)

        oracle = self.oracle_copy()
        oracle["scenarios"][0]["evidence_refs"] = ["qemu-mixedmode-htab"]
        with self.assertRaisesRegex(subject.ManifestError,
                                   "scenario evidence does not support event"):
            subject.validate_oracle_fixture(oracle, self.manifest)

        oracle = self.oracle_copy()
        oracle["scenarios"][0]["relationships"][0]["events"][0] = "missing"
        with self.assertRaisesRegex(subject.ManifestError, "unknown alias"):
            subject.validate_oracle_fixture(oracle, self.manifest)

    def test_assertions_require_shared_evidence_of_the_right_scope(self):
        oracle = self.oracle_copy()
        oracle["scenarios"][5]["evidence_refs"] = ["rom901-disassembly"]
        with self.assertRaisesRegex(subject.ManifestError,
                                   "requires shared qemu-portable"):
            subject.validate_oracle_fixture(oracle, self.manifest)

        oracle = self.oracle_copy()
        oracle["scenarios"][1]["evidence_refs"] = ["research-1006"]
        with self.assertRaisesRegex(subject.ManifestError,
                                   "requires shared static-hashed"):
            subject.validate_oracle_fixture(oracle, self.manifest)

        oracle = self.oracle_copy()
        oracle["scenarios"][1]["evidence_refs"] = ["rom901-disassembly"]
        with self.assertRaisesRegex(subject.ManifestError,
                                   "requires dynamic evidence"):
            subject.validate_oracle_fixture(oracle, self.manifest)

    def test_consumer_before_producer_rejects(self):
        oracle = self.oracle_copy()
        scenario = oracle["scenarios"][5]
        scenario["events"][1]["ordinal"] = 9
        with self.assertRaisesRegex(subject.ManifestError,
                                   "consumer-before-producer"):
            subject.validate_oracle_fixture(oracle, self.manifest)

    def test_transaction_mismatch_rejects(self):
        oracle = self.oracle_copy()
        oracle["scenarios"][5]["events"][2]["transaction"] = "other-transaction"
        with self.assertRaisesRegex(subject.ManifestError,
                                   "transaction mismatch"):
            subject.validate_oracle_fixture(oracle, self.manifest)

    def test_portable_oracle_cannot_assert_run_local_addresses(self):
        oracle = self.oracle_copy()
        oracle["scenarios"][5]["events"][1]["attributes"]["gpa"] = "000d9a58"
        with self.assertRaisesRegex(subject.ManifestError,
                                   "unknown or run-local"):
            subject.validate_oracle_fixture(oracle, self.manifest)

    def test_zero_relationships_rejects(self):
        oracle = self.oracle_copy()
        oracle["scenarios"][0]["relationships"] = []
        with self.assertRaisesRegex(subject.ManifestError, "zero evaluated"):
            subject.validate_oracle_fixture(oracle, self.manifest)

    def test_attribute_or_integer_relationship_mismatch_rejects(self):
        oracle = self.oracle_copy()
        oracle["scenarios"][5]["events"][2]["attributes"]["operand_offset"] = 4
        with self.assertRaisesRegex(subject.ManifestError,
                                   "integer delta mismatch"):
            subject.validate_oracle_fixture(oracle, self.manifest)

        oracle = self.oracle_copy()
        oracle["scenarios"][5]["events"][3]["attributes"]["stored_ref"] = "wrong"
        with self.assertRaisesRegex(subject.ManifestError,
                                   "attribute mismatch"):
            subject.validate_oracle_fixture(oracle, self.manifest)

        oracle = self.oracle_copy()
        relation = next(
            item for item in oracle["scenarios"][5]["relationships"]
            if item["kind"] == "attribute_equals" and
            item["attribute"] == "translation_identity")
        relation["value"] = 0
        with self.assertRaisesRegex(subject.ManifestError,
                                   "asserted value mismatch"):
            subject.validate_oracle_fixture(oracle, self.manifest)

    def test_every_admitted_event_must_be_relationship_checked(self):
        oracle = self.oracle_copy()
        scenario = oracle["scenarios"][0]
        scenario["relationships"] = [{
            "kind": "attribute_equals",
            "event": "dispatch",
            "attribute": "object_ref",
            "value": "stream-word-0",
        }]
        with self.assertRaisesRegex(subject.ManifestError,
                                   "chronology does not cover every event"):
            subject.validate_oracle_fixture(oracle, self.manifest)

    def test_self_relationships_do_not_count_as_coverage(self):
        oracle = self.oracle_copy()
        scenario = oracle["scenarios"][0]
        scenario["relationships"][2] = {
            "kind": "attribute_equal",
            "left": {"event": "fetch", "attribute": "object_ref"},
            "right": {"event": "fetch", "attribute": "object_ref"},
        }
        with self.assertRaisesRegex(subject.ManifestError,
                                   "self-equality is not a relationship"):
            subject.validate_oracle_fixture(oracle, self.manifest)

    def test_portable_words_semantics_signature_and_return_join_are_checked(self):
        for alias, attribute, replacement in (
                ("mixedmode-producer", "source_signature_be", "dead"),
                ("mixedmode-target-word-0", "word_be", "dead"),
                ("mixedmode-target-word-1", "word_be", "beef"),
                ("mixedmode-target-word-0", "translation_delta", 4096),
                ("mixedmode-target-word-1", "translation_identity", True)):
            oracle = self.oracle_copy()
            event = next(
                item for item in oracle["scenarios"][5]["events"]
                if item["alias"] == alias)
            event["attributes"][attribute] = replacement
            with self.subTest(alias=alias, attribute=attribute):
                with self.assertRaisesRegex(subject.ManifestError,
                                           "asserted value mismatch"):
                    subject.validate_oracle_fixture(oracle, self.manifest)

        oracle = self.oracle_copy()
        event = next(
            item for item in oracle["scenarios"][5]["events"]
            if item["alias"] == "mixedmode-target-word-1")
        event["attributes"]["access_semantics"] = "invented"
        with self.assertRaisesRegex(subject.ManifestError,
                                   "unsupported portable semantic"):
            subject.validate_oracle_fixture(oracle, self.manifest)

        oracle = self.oracle_copy()
        event = next(
            item for item in oracle["scenarios"][5]["events"]
            if item["alias"] == "mixedmode-target-word-1")
        event["attributes"]["resolved_offset"] = 4
        with self.assertRaisesRegex(subject.ManifestError,
                                   "integer delta mismatch"):
            subject.validate_oracle_fixture(oracle, self.manifest)

        oracle = self.oracle_copy()
        event = next(
            item for item in oracle["scenarios"][1]["events"]
            if item["alias"] == "return-push")
        event["attributes"]["stored_ref"] = "wrong-return"
        with self.assertRaisesRegex(subject.ManifestError,
                                   "attribute mismatch"):
            subject.validate_oracle_fixture(oracle, self.manifest)

    def test_nested_exception_parent_loss_rejects(self):
        oracle = self.oracle_copy()
        nested = oracle["scenarios"][4]
        event = next(
            item for item in nested["events"]
            if item["alias"] == "inner-resumed-fetch")
        event["attributes"]["parent_transaction"] = "root-0"
        with self.assertRaisesRegex(subject.ManifestError, "mixed parents"):
            subject.validate_oracle_fixture(oracle, self.manifest)

    def test_transaction_parent_graph_is_consistent_and_acyclic(self):
        oracle = self.oracle_copy()
        nested = oracle["scenarios"][4]
        for event in nested["events"]:
            if event["transaction"] == "outer-exception-0":
                event["attributes"]["parent_transaction"] = "outer-exception-0"
        with self.assertRaisesRegex(subject.ManifestError, "self-parented"):
            subject.validate_oracle_fixture(oracle, self.manifest)

        oracle = self.oracle_copy()
        nested = oracle["scenarios"][4]
        event = next(
            item for item in nested["events"]
            if item["alias"] == "inner-handler")
        event["attributes"]["parent_transaction"] = "root-0"
        with self.assertRaisesRegex(subject.ManifestError, "mixed parents"):
            subject.validate_oracle_fixture(oracle, self.manifest)

        oracle = self.oracle_copy()
        nested = oracle["scenarios"][4]
        for event in nested["events"]:
            if event["transaction"] == "outer-exception-0":
                event["attributes"]["parent_transaction"] = "inner-exception-0"
        with self.assertRaisesRegex(subject.ManifestError, "cyclic"):
            subject.validate_oracle_fixture(oracle, self.manifest)

        oracle = self.oracle_copy()
        nested = oracle["scenarios"][4]
        for event in nested["events"]:
            if event["transaction"] == "outer-exception-0":
                event["attributes"]["parent_transaction"] = "root-invented"
        with self.assertRaisesRegex(subject.ManifestError, "unknown parent"):
            subject.validate_oracle_fixture(oracle, self.manifest)

    def test_static_source_windows_are_asserted(self):
        for scenario_index, alias in (
                (1, "producer"),
                (3, "inner-producer")):
            oracle = self.oracle_copy()
            event = next(
                item for item in oracle["scenarios"][scenario_index]["events"]
                if item["alias"] == alias)
            event["attributes"]["source_signature_be"] = "dead"
            with self.subTest(alias=alias):
                with self.assertRaisesRegex(subject.ManifestError,
                                           "asserted value mismatch"):
                    subject.validate_oracle_fixture(oracle, self.manifest)

    def test_duplicate_json_keys_reject_before_schema_validation(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            path = Path(temp_dir) / "duplicate.json"
            path.write_text('{"schema_version": 1, "schema_version": 1}')
            with self.assertRaisesRegex(subject.ManifestError,
                                       "duplicate JSON key"):
                subject.load_json_strict(path)


if __name__ == "__main__":
    unittest.main()
