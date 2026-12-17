#!/usr/bin/env python3
"""Cross-language protocol constant parity check across C/C++, Rust, and Go."""

from __future__ import annotations

from pathlib import Path
import re
import unittest

UNCLASSIC_DIR = Path(__file__).resolve().parent
REPO_ROOT = UNCLASSIC_DIR.parents[2]


def _eval_int_expr(expr: str) -> int:
    cleaned = expr.strip()
    cleaned = re.sub(r"\b(\d+)[uUlL]+\b", r"\1", cleaned)
    cleaned = re.sub(r"\b(0x[0-9a-fA-F]+)[uUlL]+\b", r"\1", cleaned)
    if not re.fullmatch(r"[0-9a-fA-FxX\s\*\(\)\+<<]+", cleaned):
        raise ValueError(f"Unsupported constant expression: {expr!r}")
    return int(eval(cleaned, {"__builtins__": {}}, {}))


def _c_define(text: str, name: str) -> int:
    m = re.search(rf"(?m)^#define\s+{re.escape(name)}\s+([^\n/]+)", text)
    if not m:
        raise AssertionError(f"Missing C #define {name}")
    return _eval_int_expr(m.group(1))


def _c_enum(text: str, name: str) -> int:
    m = re.search(rf"(?m)^\s*{re.escape(name)}\s*=\s*([^,\n/]+)", text)
    if not m:
        raise AssertionError(f"Missing C enum {name}")
    return _eval_int_expr(m.group(1))


def _rust_const(text: str, name: str) -> int:
    m = re.search(rf"(?m)^\s*(?:pub(?:\([^)]*\))?\s+)?const\s+{re.escape(name)}\s*:\s*[^=]+=\s*([^;]+);", text)
    if not m:
        raise AssertionError(f"Missing Rust const {name}")
    return _eval_int_expr(m.group(1))


def _go_const(text: str, name: str) -> int:
    m = re.search(rf"(?m)^\s*{re.escape(name)}(?:\s+\w+)?\s*=\s*([^\n/]+)", text)
    if not m:
        raise AssertionError(f"Missing Go const {name}")
    return _eval_int_expr(m.group(1))


class ProtocolParityTests(unittest.TestCase):
    def test_abi_wire_and_limits_parity(self) -> None:
        abi_c = (REPO_ROOT / "SheepShaver/src/include/unclassic_abi_v3.h").read_text()
        proto_rs = (UNCLASSIC_DIR / "supervisor/src/protocol.rs").read_text()
        mux_go = (UNCLASSIC_DIR / "applications/mux/keys.go").read_text()

        self.assertEqual(_c_define(abi_c, "UC3_ABI_VERSION"), 3)
        self.assertEqual(_c_define(abi_c, "UC3_HDR_LEN"), 28)

        pairs = [
            ("UC3_MAX_SESSIONS", "UC3_MAX_SESSIONS", "MaxSessions"),
            ("UC3_MIN_WIDTH", "UC3_MIN_WIDTH", "MinWidth"),
            ("UC3_MAX_WIDTH", "UC3_MAX_WIDTH", "MaxWidth"),
            ("UC3_MIN_HEIGHT", "UC3_MIN_HEIGHT", "MinHeight"),
            ("UC3_MAX_HEIGHT", "UC3_MAX_HEIGHT", "MaxHeight"),
            ("UC3_MAX_APP_ID_LEN", "UC3_MAX_APP_ID_LEN", "MaxAppIDLen"),
            ("UC3_MUX_HDR_LEN", "UC3_MUX_HDR_LEN", "MuxHeaderLen"),
            ("UC3_MUX_MAX_PAYLOAD", "UC3_MUX_MAX_PAYLOAD", "MuxMaxPayload"),
        ]
        for c_name, rs_name, go_name in pairs:
            c_val = _c_define(abi_c, c_name)
            rs_val = _rust_const(proto_rs, rs_name)
            go_val = _go_const(mux_go, go_name)
            self.assertEqual(c_val, rs_val, f"{c_name} != {rs_name}")
            self.assertEqual(c_val, go_val, f"{c_name} != {go_name}")

        self.assertEqual(_c_define(abi_c, "UC3_HOST_HDR_LEN"), _rust_const(proto_rs, "UC3_HOST_HDR_LEN"))

    def test_profile_caps_parity(self) -> None:
        profile_h = (UNCLASSIC_DIR / "applications/mac/profile.h").read_text()
        catalog_rs = (UNCLASSIC_DIR / "supervisor/src/rfb/catalog.rs").read_text()

        self.assertEqual(_c_enum(profile_h, "UC_PROF_CAP_BROWSER"), _rust_const(catalog_rs, "UC_PROF_CAP_BROWSER"))
        self.assertEqual(_c_enum(profile_h, "UC_PROF_CAP_DOCUMENT"), _rust_const(catalog_rs, "UC_PROF_CAP_DOCUMENT"))
        self.assertEqual(_rust_const(catalog_rs, "UC_PROF_CAP_NONE"), 0)

    def test_flatpak_id_and_inbox_parity(self) -> None:
        store_c = (UNCLASSIC_DIR / "applications/mac/store.c").read_text()
        store_clone_h = (UNCLASSIC_DIR / "applications/mac/store_clone.h").read_text()
        pkgd_go = (UNCLASSIC_DIR / "applications/pkgd/main.go").read_text()
        mux_inbox_go = (UNCLASSIC_DIR / "applications/mux/inbox.go").read_text()

        self.assertIn("char flatpak_id[256];", store_clone_h)
        self.assertIn("v3InstallOp, v3RequestItem->flatpak_id,", store_c)
        self.assertIn("len(id) > 255", pkgd_go)

        subdir_match = re.search(r'(?m)^\s*inboxSubdir\s*=\s*"([^"]+)"', mux_inbox_go)
        self.assertIsNotNone(subdir_match)
        subdir = subdir_match.group(1)
        self.assertIn(f'"--filesystem=xdg-data/{subdir}:ro"', pkgd_go)


if __name__ == "__main__":
    unittest.main()
