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

HERE = Path(__file__).resolve().parents[1]
REPO_ROOT = HERE.parents[1]
for _sub in (HERE, HERE / "core"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))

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

            # Corrupt snapshot manifest nested fields (network.mode, ram_layout)
            snap_path = root / cfv.FIXTURES_REL_DIR / "snapshot-manifest-v1.json"
            snap_doc = json.loads(snap_path.read_text(encoding="utf-8"))
            snap_doc["network"]["mode"] = "bogus"
            snap_path.write_text(json.dumps(snap_doc), encoding="utf-8")
            errs = cfv.validate_fixtures(root)
            self.assertTrue(any("network.mode" in e for e in errs), errs)

            snap_doc["network"]["mode"] = "slirp"
            del snap_doc["ram_layout"]["vram"]
            snap_path.write_text(json.dumps(snap_doc), encoding="utf-8")
            errs = cfv.validate_fixtures(root)
            self.assertTrue(any("ram_layout.vram" in e for e in errs), errs)

            # Corrupt legacy vms array to object without schema
            legacy_vms = root / cfv.FIXTURES_REL_DIR / "vms-legacy-array.json"
            legacy_vms.write_text("{}", encoding="utf-8")
            errs = cfv.validate_fixtures(root)
            self.assertTrue(any("vms-legacy-array.json" in e for e in errs), errs)

            # Corrupt .sheepstation mac pointer fixture schema
            ptr_path = root / cfv.FIXTURES_REL_DIR / "mac-pointer-v1.json"
            ptr_doc = json.loads(ptr_path.read_text(encoding="utf-8"))
            ptr_doc["schema"] = "sheepstation-mac-pointer/99"
            ptr_path.write_text(json.dumps(ptr_doc), encoding="utf-8")
            errs = cfv.validate_fixtures(root)
            self.assertTrue(any("mac-pointer-v1.json" in e for e in errs), errs)

            # Corrupt SheepPkg trust store fixture (bad schema, uppercase pubkey, duplicate key_id)
            trust_path = root / cfv.FIXTURES_REL_DIR / "sheeppkg-trust-v1.json"
            trust_orig = json.loads(trust_path.read_text(encoding="utf-8"))
            trust_bad_schema = dict(trust_orig, schema="sheepstation-sheeppkg-trust/99")
            trust_path.write_text(json.dumps(trust_bad_schema), encoding="utf-8")
            errs = cfv.validate_fixtures(root)
            self.assertTrue(any("sheeppkg-trust-v1.json" in e for e in errs), errs)

            trust_bad_hex = json.loads(json.dumps(trust_orig))
            trust_bad_hex["keys"][0]["pubkey_x963_hex"] = trust_bad_hex["keys"][0]["pubkey_x963_hex"].upper()
            trust_path.write_text(json.dumps(trust_bad_hex), encoding="utf-8")
            errs = cfv.validate_fixtures(root)
            self.assertTrue(any("sheeppkg-trust-v1.json" in e for e in errs), errs)

            trust_dup = json.loads(json.dumps(trust_orig))
            trust_dup["keys"].append(dict(trust_dup["keys"][0]))
            trust_path.write_text(json.dumps(trust_dup), encoding="utf-8")
            errs = cfv.validate_fixtures(root)
            self.assertTrue(any("sheeppkg-trust-v1.json" in e for e in errs), errs)

            # Corrupt Upgrade Disc catalog fixture (bad schema, bad OS version)
            ud_path = root / cfv.FIXTURES_REL_DIR / "upgrade-disc-v1.json"
            ud_orig = json.loads(ud_path.read_text(encoding="utf-8"))
            ud_bad_schema = dict(ud_orig, schema="sheepstation-upgrade-disc/99")
            ud_path.write_text(json.dumps(ud_bad_schema), encoding="utf-8")
            errs = cfv.validate_fixtures(root)
            self.assertTrue(any("upgrade-disc-v1.json" in e for e in errs), errs)

            ud_bad_os = dict(ud_orig, target_os_version="8.6")
            ud_path.write_text(json.dumps(ud_bad_os), encoding="utf-8")
            errs = cfv.validate_fixtures(root)
            self.assertTrue(any("upgrade-disc-v1.json" in e for e in errs), errs)

    def test_version_drift_without_doc_updates_fails(self):
        mutations = (
            (
                "SheepStation/core/src/mcp/auth.rs",
                'schema: 1',
                'schema: 2',
                "mcp_clients_schema",
            ),
            (
                "SheepStation/core/src/mcp/audit.rs",
                '"audit.jsonl"',
                '"audit2.jsonl"',
                "mcp_audit_filename",
            ),
            (
                "SheepStation/src-tauri/unclassic-runtime.json",
                '"schemaVersion": 1',
                '"schemaVersion": 2',
                "unclassic_manifest_schema",
            ),
            (
                "SheepStation/core/src/unclassic_runtime.rs",
                'manifest.schema_version != 1',
                'manifest.schema_version != 2',
                "unclassic_reader_schema",
            ),
            (
                "SheepShaver/src/Unix/vm_snapshot_runtime.cpp",
                'w.WriteU32(2u)',
                'w.WriteU32(3u)',
                "snapshot_clocks_writer",
            ),
            (
                "SheepShaver/src/Unix/vm_snapshot_runtime.cpp",
                'ver != 1u && ver != 2u',
                'ver != 1u && ver != 3u',
                "snapshot_clocks_reader",
            ),
            (
                "SheepStation/core/src/snapshots.rs",
                "pub const SNAPSHOT_FORMAT_VERSION: u32 = 1;",
                "pub const SNAPSHOT_FORMAT_VERSION: u32 = 2;",
                "snapshot_format_version_rs",
            ),
            (
                "SheepShaver/src/Unix/vm_snapshot_runtime.cpp",
                "if (nvram_sec->schema_version != 1u)",
                "if (nvram_sec->schema_version != 2u)",
                "snapshot_nvram_section_schema_version",
            ),
            (
                "SheepStation/core/src/software_update.rs",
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
            (
                "SheepStation/src-tauri/pdf-converter.json",
                '"schemaVersion": 1,',
                '"schemaVersion": 2,',
                "pdf_converter_manifest_json",
            ),
            (
                "SheepShaver/tools/make-guest-tools-disc.py",
                'BUNDLE_SCHEMA = "sheepstation-guest-tools-bundle/1"',
                'BUNDLE_SCHEMA = "sheepstation-guest-tools-bundle/2"',
                "guest_tools_bundle_schema_py",
            ),
            (
                "SheepStation/core/src/nvram_ownership.rs",
                'bytes[..8].copy_from_slice(b"NSNVI001");',
                'bytes[..8].copy_from_slice(b"NSNVI002");',
                "nvram_ownership_intent_magic_rs",
            ),
            (
                "SheepStation/core/src/nvram_reset.rs",
                "if plan.schema != 1 || plan.profile != id",
                "if plan.schema != 2 || plan.profile != id",
                "nvram_reset_plan_schema_rs",
            ),
            (
                "SheepStation/core/src/profile_policy.rs",
                "if plan.schema != 1",
                "if plan.schema != 2",
                "profile_policy_plan_schema_rs",
            ),
            (
                "SheepStation/core/src/mac_pointer.rs",
                'pub const MAC_POINTER_SCHEMA: &str = "sheepstation-mac-pointer/1";',
                'pub const MAC_POINTER_SCHEMA: &str = "sheepstation-mac-pointer/2";',
                "mac_pointer_schema_rs",
            ),
            (
                "SheepStation/core/src/sheeppkg_v2.rs",
                'pub const SHEEPPKG_TRUST_STORE_SCHEMA: &str = "sheepstation-sheeppkg-trust/1";',
                'pub const SHEEPPKG_TRUST_STORE_SCHEMA: &str = "sheepstation-sheeppkg-trust/2";',
                "sheeppkg_trust_store_schema_rs",
            ),
            (
                "SheepStation/core/src/sheeppkg_v2.rs",
                'pub const UPGRADE_DISC_SCHEMA: &str = "sheepstation-upgrade-disc/1";',
                'pub const UPGRADE_DISC_SCHEMA: &str = "sheepstation-upgrade-disc/2";',
                "upgrade_disc_schema_rs",
            ),
            (
                "SheepShaver/src/extfs.cpp",
                "extfs_put_u32(buf, &pos, use_v2 ? 2u : 1u);",
                "extfs_put_u32(buf, &pos, use_v2 ? 3u : 1u);",
                "extfs_cnid_save_version",
            ),
            (
                "SheepShaver/src/extfs.cpp",
                "(ver != 1u && ver != 2u)",
                "(ver != 1u && ver != 3u)",
                "extfs_cnid_load_version",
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

    def test_row_scoped_inventory_check_rejects_cross_row_match(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _copy_monitored_tree(root)
            inv_path = root / cfv.PERSISTENT_FORMATS_DOC
            text = inv_path.read_text(encoding="utf-8")
            # Change vms.json row's Version/schema cell `2` -> `9`; even though `2`
            # still appears in software-update-schedule.json's row, vms_json_schema fails.
            old_row = "| **Library manifest (`vms.json`)** | `~/Library/Application Support/SheepStation/VMs/vms.json` | JSON `Envelope` (`schema`, `revision`, `incarnations`, `profiles`) | `2` |"
            new_row = old_row.replace("| `2` |", "| `9` |")
            self.assertIn(old_row, text)
            inv_path.write_text(text.replace(old_row, new_row, 1), encoding="utf-8")
            ok, errors = cfv.check_repo(root)
            self.assertFalse(ok)
            self.assertTrue(any("vms_json_schema" in e for e in errors), errors)

    def test_missing_or_stale_compatibility_section_fails_without_diff_base(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _copy_monitored_tree(root)
            rel_notes = root / cfv.RELEASE_NOTES_DOC
            orig = rel_notes.read_text(encoding="utf-8")

            # Removing Compatibility section fails
            rel_notes.write_text(orig.replace("## Compatibility", "## Notes"), encoding="utf-8")
            ok, errors = cfv.check_repo(root)
            self.assertFalse(ok)
            self.assertTrue(any("Compatibility" in e for e in errors), errors)

            # Dropping a tracked format token inside Compatibility fails even without --diff-base
            rel_notes.write_text(orig.replace("`schema: 2`", "`schema: 99`"), encoding="utf-8")
            ok, errors = cfv.check_repo(root)
            self.assertFalse(ok)
            self.assertTrue(any("Compatibility section missing" in e for e in errors), errors)

    def test_diff_coupling_requires_inventory_changelog_and_release_notes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _copy_monitored_tree(root)
            subprocess.run(["git", "init", "-q", str(root)], check=True, timeout=60)
            subprocess.run(["git", "-C", str(root), "config", "user.name", "Test"], check=True, timeout=60)
            subprocess.run(["git", "-C", str(root), "config", "user.email", "test@example.invalid"], check=True, timeout=60)
            subprocess.run(["git", "-C", str(root), "add", "."], check=True, timeout=60)
            subprocess.run(["git", "-C", str(root), "commit", "-q", "-m", "base"], check=True, timeout=60)

            # Bump SNAPSHOT_FORMAT_VERSION without touching any docs -> diff coupling fails (all 3 docs)
            snap_rs = root / "SheepStation/core/src/snapshots.rs"
            snap_rs.write_text(
                snap_rs.read_text(encoding="utf-8").replace(
                    "pub const SNAPSHOT_FORMAT_VERSION: u32 = 1;",
                    "pub const SNAPSHOT_FORMAT_VERSION: u32 = 2;",
                    1,
                ),
                encoding="utf-8",
            )
            errs = cfv.check_diff_coupling(root, "HEAD")
            self.assertEqual(len(errs), 3, errs)

            # Update PERSISTENT-FORMATS.md and CHANGELOG.md only -> still fails for RELEASE-NOTES.md
            inv = root / cfv.PERSISTENT_FORMATS_DOC
            inv.write_text(inv.read_text(encoding="utf-8") + "\n- bumped to 2\n", encoding="utf-8")
            chg = root / cfv.CHANGELOG_DOC
            chg.write_text(chg.read_text(encoding="utf-8") + "\n- snapshot format_version 2\n", encoding="utf-8")
            errs = cfv.check_diff_coupling(root, "HEAD")
            self.assertEqual(len(errs), 1, errs)
            self.assertIn("RELEASE-NOTES.md", errs[0])

            # Update RELEASE-NOTES.md as well -> diff coupling passes
            rel = root / cfv.RELEASE_NOTES_DOC
            rel.write_text(rel.read_text(encoding="utf-8") + "\n- snapshot format_version 2\n", encoding="utf-8")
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
