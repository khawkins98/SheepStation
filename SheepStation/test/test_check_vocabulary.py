#!/usr/bin/env python3
"""Regression tests for check-vocabulary.sh and strip_rust_cfg_test.py."""

from __future__ import annotations

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TEST_DIR = Path(__file__).resolve().parent


class CheckVocabularyRegressionTests(unittest.TestCase):
    def _run_gate(self, rust_body: str, core_body: str = "") -> subprocess.CompletedProcess[str]:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "src").mkdir()
            (root / "src/ok.ts").write_text('export const label = "Mac";\n', encoding="utf-8")
            (root / "src-tauri/src").mkdir(parents=True)
            (root / "src-tauri/src/sample.rs").write_text(rust_body, encoding="utf-8")
            (root / "core/src").mkdir(parents=True)
            (root / "core/src/error.rs").write_text(core_body, encoding="utf-8")
            (root / "test").mkdir()
            for name in ("check-vocabulary.sh", "strip_rust_cfg_test.py"):
                shutil.copy2(TEST_DIR / name, root / "test" / name)
            (root / "test/check-vocabulary.sh").chmod(0o755)
            (root / "test/vocabulary-baseline.txt").write_text("0\n", encoding="utf-8")
            return subprocess.run(
                ["bash", "test/check-vocabulary.sh"],
                cwd=root,
                capture_output=True,
                text=True,
                check=False,
            )

    def test_catches_core_error(self) -> None:
        proc = self._run_gate("", 'const ERROR: &str = "This VM has no disk";')
        self.assertNotEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("core/src/error.rs:1:", proc.stderr)

    def test_catches_vm_string_after_inline_cfg_test_helper(self) -> None:
        src = '''
#[cfg(test)]
fn inline_test_helper() -> &'static str {
    let decoy_brace = "}";
    let _raw = r#"{"VM in test raw string"}"#;
    /* nested /* } comment inside test */ */
    let _ch = '}';
    let _ = (decoy_brace, "This VM inside test must be skipped");
    "VM"
}

pub fn user_facing_error() -> &'static str {
    "This VM has no disk"
}
'''
        proc = self._run_gate(src)
        self.assertNotEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("sample.rs:13:", proc.stderr)
        self.assertNotIn("This VM inside test must be skipped", proc.stderr)

    def test_cfg_test_struct_fields_and_literals_do_not_mask_subsequent_production_code(self) -> None:
        src = '''
struct MediaInspection {
    path: String,
    #[cfg(test)]
    hfs_start: Option<Result<u64, String>>,
    volume: String,
}

struct Session {
    handle: u64,
    #[cfg(test)]
    fault: Option<String>,
}

impl Session {
    fn from_handle(handle: u64) -> Self {
        Self {
            handle,
            #[cfg(test)]
            fault: None
        }
    }
}

pub fn leaked_error() -> &'static str {
    "This VM escaped after struct cfg(test) fields"
}
'''
        proc = self._run_gate(src)
        self.assertNotEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("sample.rs:26:", proc.stderr)

    def test_cfg_test_array_return_type_and_nested_cfg_all_keep_full_item_masked(self) -> None:
        src = '''
#[cfg(test)]
fn array_ret_helper() -> [u8; 4] {
    let _ = "VM inside array return fn";
    [0; 4]
}

#[cfg(all(test, any(unix, macos)))]
fn nested_cfg_helper() -> &'static str {
    "VM inside nested cfg(all(test, ...))"
}

#[cfg(test)]
mod top_helpers {
    pub fn helper() -> &'static str { "VM in test mod" }
}

#[cfg(all(test, feature = "ui-test"))]
mod gated_tests {
    pub fn helper() -> &'static str { "VM in cfg(all(test, ...))" }
}

pub fn ok_mac_fn() -> &'static str {
    "This Mac works"
}
'''
        proc = self._run_gate(src)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)

        src_any = '''
#[cfg(any(test, debug_assertions))]
pub fn debug_msg() -> &'static str {
    "This VM is exposed in debug builds"
}
'''
        proc_any = self._run_gate(src_any)
        self.assertNotEqual(proc_any.returncode, 0)


if __name__ == "__main__":
    unittest.main()
