#!/usr/bin/env python3
"""Unit and red-test suite for SheepShaver/tools/check_format_versions.py."""

from __future__ import annotations

import contextlib
import hashlib
import io
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import check_format_versions as cfv  # noqa: E402


def _copy_monitored_tree(dst: Path) -> None:
    rel_paths = {spec.source_path for spec in cfv.FORMAT_SPECS} | {
        cfv.PERSISTENT_FORMATS_DOC,
        cfv.CHANGELOG_DOC,
        cfv.RELEASE_NOTES_DOC,
    }
    for rel in rel_paths:
        target = dst / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(REPO_ROOT / rel, target)
    shutil.copytree(REPO_ROOT / cfv.FIXTURES_REL_DIR, dst / cfv.FIXTURES_REL_DIR)


class FormatVersionCheckTests(unittest.TestCase):
    def test_live_repo_passes(self):
        out = io.StringIO()
        err = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = cfv.main(["--root", str(REPO_ROOT)])
        self.assertEqual(rc, 0, err.getvalue())
        self.assertIn("check_format_versions: PASS", out.getvalue())

    def test_legacy_and_current_fixtures_parse_cleanly(self):
        errors = cfv.validate_fixtures(REPO_ROOT)
        self.assertEqual(errors, [])

        legacy_vms = json.loads(
            (REPO_ROOT / cfv.FIXTURES_REL_DIR / "vms-legacy-array.json").read_text(encoding="utf-8")
        )
        self.assertIsInstance(legacy_vms, list)
        self.assertEqual(legacy_vms[0]["id"], "a")
        self.assertEqual(legacy_vms[0]["future"]["opaque"], [255, 0, 17])

    def test_corrupted_fixtures_fail_closed(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _copy_monitored_tree(root)

            # Corrupt NVRAM store magic and verify failure
            nvram_bin = root / cfv.FIXTURES_REL_DIR / "nvram-store-v1.bin"
            bad_nvram = bytearray(nvram_bin.read_bytes())
            bad_nvram[7] = ord("2")
            nvram_bin.write_bytes(bytes(bad_nvram))
            errs = cfv.validate_fixtures(root)
            self.assertTrue(any("nvram-store-v1.bin" in e for e in errs), errs)

            # Corrupt snapshot state.bin trailing SHA-256 and verify failure
            state_bin = root / cfv.FIXTURES_REL_DIR / "state-header-v1.bin"
            bad_state = bytearray(state_bin.read_bytes())
            bad_state[-1] ^= 0xFF
            state_bin.write_bytes(bytes(bad_state))
            errs = cfv.validate_fixtures(root)
            self.assertTrue(any("state-header-v1.bin" in e for e in errs), errs)

            # Corrupt legacy vms array to object without schema
            legacy_vms = root / cfv.FIXTURES_REL_DIR / "vms-legacy-array.json"
            legacy_vms.write_text("{}", encoding="utf-8")
            errs = cfv.validate_fixtures(root)
            self.assertTrue(any("vms-legacy-array.json" in e for e in errs), errs)

    def test_version_drift_without_doc_updates_fails(self):
        mutations = (
            (
                "SheepStation/src-tauri/src/snapshots.rs",
                "pub const SNAPSHOT_FORMAT_VERSION: u32 = 1;",
                "pub const SNAPSHOT_FORMAT_VERSION: u32 = 2;",
                "snapshot_format_version_rs",
            ),
            (
                "SheepStation/src-tauri/src/software_update.rs",
                "pub const SCHEMA: u32 = 2;",
                "pub const SCHEMA: u32 = 3;",
                "software_update_schema",
            ),
            (
                "SheepShaver/src/machine/nvram_image.cpp",
                'memcpy(b.data(), "NSNVRAM1", 8);',
                'memcpy(b.data(), "NSNVRAM2", 8);',
                "nvram_store_magic",
            ),
            (
                "SheepShaver/src/machine/vm_snapshot.cpp",
                "{'S', 'S', 'V', 'M', 'S', 'T', '0', '1'}",
                "{'S', 'S', 'V', 'M', 'S', 'T', '0', '2'}",
                "snapshot_state_magic_cpp",
            ),
        )
        for rel_path, old, new, expected_id in mutations:
            with self.subTest(expected_id=expected_id), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                _copy_monitored_tree(root)
                target = root / rel_path
                text = target.read_text(encoding="utf-8")
                self.assertIn(old, text)
                target.write_text(text.replace(old, new, 1), encoding="utf-8")
                ok, errors = cfv.check_repo(root)
                self.assertFalse(ok)
                self.assertTrue(any(expected_id in e for e in errors), errors)

    def test_missing_compatibility_section_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _copy_monitored_tree(root)
            rel_notes = root / cfv.RELEASE_NOTES_DOC
            rel_notes.write_text(
                rel_notes.read_text(encoding="utf-8").replace("## Compatibility", "## Notes"),
                encoding="utf-8",
            )
            ok, errors = cfv.check_repo(root)
            self.assertFalse(ok)
            self.assertTrue(any("Compatibility" in e for e in errors), errors)

    def test_diff_coupling_requires_both_inventory_and_release_notes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _copy_monitored_tree(root)
            subprocess.run(["git", "init", "-q", str(root)], check=True)
            subprocess.run(["git", "-C", str(root), "config", "user.name", "Test"], check=True)
            subprocess.run(["git", "-C", str(root), "config", "user.email", "test@example.invalid"], check=True)
            subprocess.run(["git", "-C", str(root), "add", "."], check=True)
            subprocess.run(["git", "-C", str(root), "commit", "-q", "-m", "base"], check=True)

            # Bump SNAPSHOT_FORMAT_VERSION without touching any docs -> diff coupling fails
            snap_rs = root / "SheepStation/src-tauri/src/snapshots.rs"
            snap_rs.write_text(
                snap_rs.read_text(encoding="utf-8").replace(
                    "pub const SNAPSHOT_FORMAT_VERSION: u32 = 1;",
                    "pub const SNAPSHOT_FORMAT_VERSION: u32 = 2;",
                    1,
                ),
                encoding="utf-8",
            )
            errs = cfv.check_diff_coupling(root, "HEAD")
            self.assertEqual(len(errs), 2, errs)

            # Update PERSISTENT-FORMATS.md only -> still fails due to missing CHANGELOG/RELEASE-NOTES update
            inv = root / cfv.PERSISTENT_FORMATS_DOC
            inv.write_text(inv.read_text(encoding="utf-8") + "\n- bumped to 2\n", encoding="utf-8")
            errs = cfv.check_diff_coupling(root, "HEAD")
            self.assertEqual(len(errs), 1, errs)
            self.assertIn("CHANGELOG.md", errs[0])

            # Update CHANGELOG.md as well -> diff coupling passes
            chg = root / cfv.CHANGELOG_DOC
            chg.write_text(chg.read_text(encoding="utf-8") + "\n- snapshot format_version 2\n", encoding="utf-8")
            errs = cfv.check_diff_coupling(root, "HEAD")
            self.assertEqual(errs, [])

    def test_binary_fixture_sha256_integrity(self):
        # Independent byte-level verification of nvram-store-v1.bin and state-header-v1.bin
        nvram = (REPO_ROOT / cfv.FIXTURES_REL_DIR / "nvram-store-v1.bin").read_bytes()
        self.assertEqual(len(nvram), 128)
        zeroed = bytearray(nvram)
        zeroed[64:128] = b"\x00" * 64
        self.assertEqual(nvram[64:128].decode("ascii"), hashlib.sha256(bytes(zeroed)).hexdigest())

        state = (REPO_ROOT / cfv.FIXTURES_REL_DIR / "state-header-v1.bin").read_bytes()
        self.assertEqual(len(state), 56)
        self.assertEqual(state[-32:], hashlib.sha256(state[:-32]).digest())


if __name__ == "__main__":
    unittest.main()
