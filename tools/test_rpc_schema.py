#!/usr/bin/env python3
"""Offline drift and structural tests for tools/rpc_schema.json and rpc_schema_gen.py."""
from __future__ import annotations

import ast
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))

import rpc_schema_gen  # noqa: E402


IN_SCOPE_READ_IDS = frozenset({14, 17, 37, 41, 46, 48, 51, 61, 66, 68, 70, 71})
TARGET_RELPATHS = (
    "SheepShaver/src/Unix/rpc.h",
    "SheepShaver/src/include/console_frame.h",
    "SheepShaver/e2e/sse2e/_rpc_schema.py",
    "SheepStation/src-tauri/src/rpc_client.rs",
    "SheepStation/src-tauri/src/console_frame.rs",
)


class RpcSchemaGenerationTests(unittest.TestCase):
    def test_generator_check_passes_with_zero_drift(self) -> None:
        drifted = rpc_schema_gen.check_or_write(
            ROOT, ROOT / "tools" / "rpc_schema.json", check_only=True
        )
        self.assertEqual(drifted, [])
        proc = subprocess.run(
            [sys.executable, str(ROOT / "tools" / "rpc_schema_gen.py"), "--check"],
            cwd=ROOT,
            capture_output=True,
            text=True,
            check=False,
            timeout=60,
        )
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("OK (zero drift)", proc.stdout)

    def test_generator_check_detects_and_repairs_drift_across_all_targets(self) -> None:
        with tempfile.TemporaryDirectory(prefix="rpc-schema-drift-") as tmp:
            tmp_root = Path(tmp)
            for rel in ("tools/rpc_schema.json", *TARGET_RELPATHS):
                dest = tmp_root / rel
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(ROOT / rel, dest)

            self.assertEqual(
                rpc_schema_gen.check_or_write(
                    tmp_root, tmp_root / "tools" / "rpc_schema.json", check_only=True
                ),
                [],
            )

            drift_mutators = {
                "SheepShaver/src/Unix/rpc.h": lambda s: s + "\n// simulated drift\n",
                "SheepShaver/src/include/console_frame.h": lambda s: s + "\n// simulated drift\n",
                "SheepShaver/e2e/sse2e/_rpc_schema.py": lambda s: s + "\n# simulated drift\n",
                "SheepStation/src-tauri/src/rpc_client.rs": lambda s: s.replace(
                    "pub const METHOD_UI_SNAPSHOT: i32 = 17;",
                    "pub const METHOD_UI_SNAPSHOT: i32 = 999;",
                    1,
                ),
                "SheepStation/src-tauri/src/console_frame.rs": lambda s: s.replace(
                    "pub const CONSOLE_FRAME_VERSION: u64 = 1;",
                    "pub const CONSOLE_FRAME_VERSION: u64 = 99;",
                    1,
                ),
            }
            for rel in TARGET_RELPATHS:
                with self.subTest(target=rel):
                    target = tmp_root / rel
                    original = target.read_text(encoding="utf-8")
                    mutated = drift_mutators[rel](original)
                    self.assertNotEqual(mutated, original)
                    target.write_text(mutated, encoding="utf-8")

                    proc = subprocess.run(
                        [
                            sys.executable,
                            str(ROOT / "tools" / "rpc_schema_gen.py"),
                            "--check",
                            "--root",
                            str(tmp_root),
                        ],
                        capture_output=True,
                        text=True,
                        check=False,
                        timeout=60,
                    )
                    self.assertNotEqual(proc.returncode, 0)
                    self.assertIn(rel, proc.stderr)

                    rpc_schema_gen.check_or_write(
                        tmp_root, tmp_root / "tools" / "rpc_schema.json", check_only=False
                    )
                    self.assertEqual(
                        rpc_schema_gen.check_or_write(
                            tmp_root, tmp_root / "tools" / "rpc_schema.json", check_only=True
                        ),
                        [],
                    )

    def test_rpc_unix_cpp_wire_markers_and_bounds_match_schema(self) -> None:
        schema = rpc_schema_gen.load_schema(ROOT / "tools" / "rpc_schema.json")
        rpc_unix = (ROOT / "SheepShaver" / "src" / "Unix" / "rpc_unix.cpp").read_text(encoding="utf-8")
        for msg in schema["rpc_messages"]:
            name = msg["name"]
            val = int(msg["value"])
            self.assertRegex(
                rpc_unix,
                rf"\b{re.escape(name)}\s*=\s*{val}\b",
                f"{name} = {val} drifted in SheepShaver/src/Unix/rpc_unix.cpp",
            )
        self.assertIn("MAX_RPC_ARRAY_BYTES = 16u * 1024u * 1024u;", rpc_unix)
        self.assertEqual(
            int(schema["framing_bounds"]["MAX_RPC_ARRAY_BYTES"]),
            16 * 1024 * 1024,
        )

    def test_rpc_server_cpp_methods_are_declared_in_schema(self) -> None:
        schema = rpc_schema_gen.load_schema(ROOT / "tools" / "rpc_schema.json")
        c_names = {m["c_name"] for m in schema["rpc_methods"]}
        rpc_server = (ROOT / "SheepShaver" / "src" / "Unix" / "rpc_server.cpp").read_text(
            encoding="utf-8"
        )
        registered = set(re.findall(r"\{\s*(RPC_METHOD_[A-Z0-9_]+)\s*,", rpc_server))
        self.assertTrue(registered, "expected ns_rpc_methods entries in rpc_server.cpp")
        self.assertEqual(registered - c_names, set())
        self.assertIn("RPC_METHOD_GUEST_AGENT_REQUEST", c_names)
        by_name = {m["c_name"]: m for m in schema["rpc_methods"]}
        self.assertEqual(by_name["RPC_METHOD_GUEST_AGENT_REQUEST"]["id"], 75)
        self.assertEqual(
            by_name["RPC_METHOD_GUEST_AGENT_REQUEST"]["capability_tier"],
            "guest_cooperative",
        )

    def test_sse2e_modules_do_not_duplicate_wire_constants(self) -> None:
        forbidden_prefixes = (
            "METHOD_",
            "RPC_METHOD_",
            "RPC_MESSAGE_",
            "RPC_TYPE_",
            "RPC_ERROR_",
            "CONSOLE_FRAME_",
            "MAX_RPC_",
            "MAX_STRING_REPLY_BYTES",
        )
        for rel in (
            "SheepShaver/e2e/sse2e/rpc.py",
            "SheepShaver/e2e/sse2e/console_frame.py",
            "SheepShaver/e2e/sse2e/volumes.py",
            "SheepShaver/e2e/sse2e/session.py",
        ):
            with self.subTest(module=rel):
                src = (ROOT / rel).read_text(encoding="utf-8")
                tree = ast.parse(src, filename=rel)
                imported_from_schema = False
                for node in tree.body:
                    if (
                        isinstance(node, ast.ImportFrom)
                        and node.module is not None
                        and node.module.endswith("_rpc_schema")
                    ):
                        imported_from_schema = True
                    if isinstance(node, ast.Assign):
                        for target in node.targets:
                            if isinstance(target, ast.Name) and target.id.startswith(
                                forbidden_prefixes
                            ):
                                self.fail(
                                    f"{rel} defines {target.id}; must import from _rpc_schema"
                                )
                self.assertTrue(
                    imported_from_schema,
                    f"{rel} must import constants from _rpc_schema",
                )

    def test_schema_in_scope_read_methods_and_tiers(self) -> None:
        schema = rpc_schema_gen.load_schema(ROOT / "tools" / "rpc_schema.json")
        in_scope = {
            int(m["id"]): m for m in schema["rpc_methods"] if m.get("in_scope_read")
        }
        self.assertEqual(set(in_scope), IN_SCOPE_READ_IDS)
        for mid, method in in_scope.items():
            self.assertEqual(method["capability_tier"], "host_observed_readonly")
            self.assertTrue(method.get("refusal_meaning"), f"method {mid} missing refusal_meaning")
            self.assertTrue(method.get("timeout_meaning"), f"method {mid} missing timeout_meaning")


if __name__ == "__main__":
    unittest.main(verbosity=2)
