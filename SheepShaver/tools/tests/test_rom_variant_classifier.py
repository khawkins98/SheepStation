#!/usr/bin/env python3
"""Unit test suite for the ROM Variant Classifier tool and CLI."""

import json
from pathlib import Path
import subprocess
import sys
import unittest

TOOLS_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = TOOLS_DIR.parent.parent
CLASSIFIER_SCRIPT = TOOLS_DIR / "core/rom_variant_classifier.py"
ROM_INSPECT_BIN = TOOLS_DIR.parent / "rom-inspect/rom-inspect"
ROM_FIXTURE = REPO_ROOT / "SheepShaver/e2e/assets/rom.rom"
GOLDEN_FIXTURE = TOOLS_DIR / "fixtures/rom_classifier_report_rom_rom.json"
V0213_GOLDEN_FIXTURE = TOOLS_DIR / "fixtures/rom_classifier_report_v0213.json"
V0213_WITNESS = Path("/Users/Shared/macemu/MacOS-ROM-9.0.4-G4-extracted.rom")
V0221_GOLDEN_FIXTURE = TOOLS_DIR / "fixtures/rom_classifier_report_v0221.json"
V0221_WITNESS = Path(
    "/Users/Shared/macemu/newworld-roms/2000-11-03 - Mac OS ROM 6.1.rom")
for _sub in (TOOLS_DIR, TOOLS_DIR / "core"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))
import rom_variant_classifier as classifier

class TestRomVariantClassifier(unittest.TestCase):

    def setUp(self):
        self.assertTrue(CLASSIFIER_SCRIPT.is_file(), f"Missing classifier script at {CLASSIFIER_SCRIPT}")
        self.assertTrue(ROM_INSPECT_BIN.is_file(), f"Missing rom-inspect at {ROM_INSPECT_BIN}")
        self.assertTrue(ROM_FIXTURE.is_file(), f"Missing ROM fixture at {ROM_FIXTURE}")
        self.assertTrue(GOLDEN_FIXTURE.is_file(), f"Missing golden report fixture at {GOLDEN_FIXTURE}")
        self.assertTrue(V0213_GOLDEN_FIXTURE.is_file(),
                        f"Missing v02.13 golden report fixture at {V0213_GOLDEN_FIXTURE}")
        self.assertTrue(V0221_GOLDEN_FIXTURE.is_file(),
                        f"Missing v02.21 golden report fixture at {V0221_GOLDEN_FIXTURE}")

    def test_owned_rom_production_cutover_manifests(self):
        """Private apply must also satisfy the independent production hash guard."""
        witnesses = [V0213_WITNESS, V0221_WITNESS,
            Path("/Users/Shared/macemu/newworld-roms/2001-07-30 - Mac OS ROM 8.4.rom"),
            Path("/Users/Shared/macemu/2001-12-19 - Mac OS ROM 9.0.1.rom"),
            Path("/Users/Shared/macemu/newworld-roms/Mac OS ROM 9.2.2 Universal.rom")]
        available = [str(path) for path in witnesses if path.is_file()]
        if not available:
            self.skipTest("exact proprietary manifest witnesses are not staged")
        subprocess.run(["make", "-C", str(ROM_INSPECT_BIN.parent),
                        "test_rom_cutover_manifest"], check=True, capture_output=True,
                       text=True, timeout=120)
        result = subprocess.run([str(ROM_INSPECT_BIN.parent / "test_rom_cutover_manifest"),
                                 *available], capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("REFUSED", result.stdout)

    def test_classifier_cli_exit_codes(self):
        """Test exit code 5 for valid un-admitted ROM fixture and exit code 2 for missing/invalid file."""
        # Valid un-admitted ROM container returns exit 5
        res = subprocess.run([sys.executable, str(CLASSIFIER_SCRIPT), str(ROM_FIXTURE)], capture_output=True, text=True, timeout=120)
        self.assertEqual(res.returncode, 5)

        # Missing file returns exit 2
        res_missing = subprocess.run([sys.executable, str(CLASSIFIER_SCRIPT), "/nonexistent/path/rom.rom"], capture_output=True, text=True, timeout=120)
        self.assertEqual(res_missing.returncode, 2)

    def test_rom_inspect_classify_rom_cli(self):
        """Test rom-inspect --classify-rom output formatting and exit code."""
        res = subprocess.run([str(ROM_INSPECT_BIN), str(ROM_FIXTURE), "--classify-rom"], capture_output=True, text=True, timeout=30)
        self.assertEqual(res.returncode, 5)
        self.assertIn("=== ROM Variant Classification Report (schema: slice16-v1) ===", res.stdout)
        self.assertIn("Byte sites total:    88", res.stdout)
        self.assertIn("=== Site-by-Site Classification Details (88 sites) ===", res.stdout)
        self.assertIn("site adb-native-completion", res.stdout)
        self.assertIn("site patch68k-sound-policy", res.stdout)

    def test_classifier_json_structure_and_88_sites(self):
        """Test JSON output schema and 88 site records."""
        res = subprocess.run([sys.executable, str(CLASSIFIER_SCRIPT), str(ROM_FIXTURE), "--json"], capture_output=True, text=True, timeout=120)
        self.assertEqual(res.returncode, 5)

        data = json.loads(res.stdout)
        self.assertEqual(data.get("schema_version"), "issue436-slice1-v1")
        self.assertIn("provenance", data)
        self.assertEqual(data["provenance"].get("file_path"), "rom.rom")
        self.assertEqual(data["provenance"].get("input_kind"), "rom-container")
        self.assertEqual(data["provenance"].get("decoded_sha256"), "0239e5dec9909476f251f058d9ece6e4130d467c069b1e026ea668995e664d6b")
        self.assertEqual(data["provenance"].get("container_hash"), "e0fc03faa589ee066c411b4603e0ac89")

        self.assertIn("artifact_identity", data)
        self.assertEqual(data["artifact_identity"].get("decoded_header_word"), "0xfd86d120")
        self.assertEqual(data["artifact_identity"].get("adb_completion_offset"), "0x0000cfb2")
        nanokernel = data["artifact_identity"].get("nanokernel", {})
        self.assertEqual(nanokernel.get("status"), "unrecognized-label")
        self.assertEqual(nanokernel.get("version_word_offset_hex"), "0x00310004")
        self.assertEqual(nanokernel.get("version_word_hex"), "0x4c00012c")
        self.assertIsNone(nanokernel.get("version_label"))
        trampoline = data["artifact_identity"].get("trampoline", {})
        self.assertEqual(trampoline.get("status"), "unique")
        self.assertEqual(trampoline.get("candidate_count"), 1)
        self.assertEqual(trampoline.get("container_offset_hex"), "0x00003000")
        self.assertEqual(trampoline.get("entry_hex"), "0x0020a1ac")
        self.assertEqual(trampoline.get("entry_stub_status"), "recognized")
        self.assertEqual(trampoline.get("file_size_bytes"), 71120)
        self.assertEqual(trampoline.get("fnv1a64"), "6fd4aca6dc9acb33")
        self.assertEqual(trampoline.get("launch_r2_hex"), "0x001000e8")
        self.assertEqual(trampoline.get("initial_r1_hex"), "0x001069d8")
        self.assertEqual(trampoline.get("ofci_shim_entry_hex"), "0x0020b000")
        self.assertEqual(len(trampoline.get("load_segments", [])), 2)

        self.assertIn("summary", data)
        self.assertEqual(data["summary"].get("total_sites"), 88)

        site_details = data.get("site_details", [])
        self.assertEqual(len(site_details), 88, f"Expected 88 site details records, got {len(site_details)}")

        # Verify key fields in site details
        for site in site_details:
            self.assertIn("name", site)
            self.assertIn(site["category"], ("a", "b", "c", "d"))
            self.assertIn("expected_offset_hex", site)
            self.assertIn("observed_offset_hex", site)
            self.assertIn("preimage_diff", site)
            self.assertIn("derivation", site)
            self.assertIn(site["status"], ("matched", "drifted", "missing", "non-derivable"))

    def test_golden_fixture_equality(self):
        """Test golden JSON fixture matches classifier output exactly across all 88 site records."""
        res = subprocess.run([sys.executable, str(CLASSIFIER_SCRIPT), str(ROM_FIXTURE), "--json"], capture_output=True, text=True, timeout=120)
        self.assertEqual(res.returncode, 5)

        actual_json = json.loads(res.stdout)
        golden_json = json.loads(GOLDEN_FIXTURE.read_text())

        self.assertEqual(actual_json["schema_version"], golden_json["schema_version"])
        self.assertEqual(actual_json["provenance"], golden_json["provenance"])
        self.assertEqual(actual_json["artifact_identity"], golden_json["artifact_identity"])
        self.assertEqual(actual_json["summary"], golden_json["summary"])
        self.assertEqual(actual_json["site_details"], golden_json["site_details"])

    def test_v0213_real_generated_fixture(self):
        """The selected real witness pins an admitted, fully matched 88-record report."""
        report = json.loads(V0213_GOLDEN_FIXTURE.read_text())
        self.assertEqual(report["provenance"], {
            "file_path": "MacOS-ROM-9.0.4-G4-extracted.rom",
            "file_size_bytes": 2430604,
            "input_kind": "rom-container",
            "decoded_sha256": "6aaa3be0f4783c70b2690e6621e54d4eef5e0068598bd27e32f1c466dca2fcbb",
            "container_hash": "97fae52ee255e1dc98d50ed77042804c",
        })
        self.assertEqual(report["artifact_identity"]["decoded_header_word"], "0xb8d0b672")
        self.assertEqual(report["artifact_identity"]["nanokernel"]["version_label"], "v02.13")
        self.assertEqual(report["artifact_identity"]["trampoline"]["fnv1a64"],
                         "a1cdc1298d48e1c8")
        self.assertEqual(report["summary"]["matched_sites"], 88)
        self.assertEqual(report["summary"]["global_errors"], [])
        self.assertEqual(report["summary"]["admission_status"], "ADMITTED")
        self.assertEqual(len(report["site_details"]), 88)
        self.assertTrue(all(site["status"] == "matched" for site in report["site_details"]))
        run_diags = next(site for site in report["site_details"]
                         if site["name"] == "patch68k-run-diags")
        self.assertEqual(run_diags["observed_offset_hex"], "0x00000116")
        self.assertEqual(
            run_diags["derivation"],
            "unique-early-two-long-branch-schema+second-call-boundary",
        )

    def test_v0213_real_fixture_regenerates_when_artifact_is_available(self):
        """Re-run the generator byte-for-byte on machines holding the proprietary witness."""
        if not V0213_WITNESS.is_file():
            self.skipTest("exact proprietary v02.13 witness is not staged")
        res = subprocess.run(
            [sys.executable, str(CLASSIFIER_SCRIPT), str(V0213_WITNESS), "--json"],
            capture_output=True, text=True, timeout=120,
        )
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertEqual(json.loads(res.stdout), json.loads(V0213_GOLDEN_FIXTURE.read_text()))

    def test_v0221_witness_matches_golden_report(self):
        """NanoKernel v02.21 (Mac OS 9.1) regenerates its frozen 88/88 report."""
        if not V0221_WITNESS.is_file():
            self.skipTest("exact proprietary v02.21 witness is not staged")
        res = subprocess.run(
            [sys.executable, str(CLASSIFIER_SCRIPT), str(V0221_WITNESS), "--json"],
            capture_output=True, text=True, timeout=120,
        )
        self.assertEqual(res.returncode, 0, res.stderr)
        data = json.loads(res.stdout)
        self.assertEqual(data, json.loads(V0221_GOLDEN_FIXTURE.read_text()))
        summary = data["summary"]
        self.assertEqual(summary["admission_status"], "ADMITTED")
        self.assertEqual(summary["matched_sites"], 88)
        self.assertEqual(summary["category_c_drifted"], 0)
        self.assertEqual(summary["category_d_non_derivable"], 0)
        self.assertTrue(all(site["status"] == "matched"
                            for site in data["site_details"]))

    def test_trampoline_identity_cardinality_is_fail_closed(self):
        """Generic identity facts report missing/ambiguous ELF sets without selecting one."""
        self.assertEqual(classifier.inspect_trampoline_elf(b"not an ELF"), {
            "status": "missing",
            "candidate_count": 0,
        })
        raw = ROM_FIXTURE.read_bytes()
        ambiguous = classifier.inspect_trampoline_elf(raw + raw)
        self.assertEqual(ambiguous.get("status"), "ambiguous")
        self.assertEqual(ambiguous.get("candidate_count"), 2)

    def test_nanokernel_version_is_measured_but_not_an_admission_key(self):
        """Packed-BCD labels retain the complete word and reject guessed labels."""
        decoded = bytearray(4 * 1024 * 1024)
        decoded[0x310004:0x310008] = bytes.fromhex("02130009")
        self.assertEqual(classifier.inspect_nanokernel_version(decoded), {
            "status": "measured",
            "version_word_offset_hex": "0x00310004",
            "version_word_hex": "0x02130009",
            "version_label": "v02.13",
        })

        decoded[0x310004:0x310008] = bytes.fromhex("02fa0009")
        unknown = classifier.inspect_nanokernel_version(decoded)
        self.assertEqual(unknown.get("status"), "unrecognized-label")
        self.assertEqual(unknown.get("version_word_hex"), "0x02fa0009")
        self.assertIsNone(unknown.get("version_label"))
        self.assertEqual(classifier.inspect_nanokernel_version(b"short"), {
            "status": "unavailable",
        })

if __name__ == "__main__":
    unittest.main()
