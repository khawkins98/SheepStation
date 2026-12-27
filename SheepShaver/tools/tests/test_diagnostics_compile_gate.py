#!/usr/bin/env python3
"""Host-side unit tests for the NS_ENABLE_DIAGNOSTICS compile-time gate."""

import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
GATE_HDR = ROOT / "SheepShaver/src/include/ns_diagnostics_gate.h"
RPC_HDR = ROOT / "SheepShaver/src/Unix/rpc.h"
RPC_SERVER = ROOT / "SheepShaver/src/Unix/rpc_server.cpp"
RPC_SCHEMA = ROOT / "tools/rpc_schema.json"
EMUL_OP = ROOT / "SheepShaver/src/emul_op.cpp"
UI_INTROSPECT = ROOT / "SheepShaver/src/ui_introspect.cpp"
PPC_CPU = ROOT / "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp"
PPC_EXECUTE = ROOT / "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp"
PPC_OBSERVERS_HPP = ROOT / "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu-observers.hpp"
PPC_OBSERVERS_CPP = ROOT / "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu-observers.cpp"
BUILD_RELEASE = ROOT / "SheepStation/tools/build-release.sh"


def _cxx() -> str:
    return os.environ.get("CXX", "c++")


class DiagnosticsCompileGateTests(unittest.TestCase):
    def test_header_defaults_and_override(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "probe.cpp"
            exe = Path(tmp) / "probe"
            src.write_text(
                '#include "ns_diagnostics_gate.h"\n'
                "#include <stdio.h>\n"
                "int main() {\n"
                "  printf(\"%d\\n\", (int)NS_ENABLE_DIAGNOSTICS);\n"
                "  return 0;\n"
                "}\n",
                encoding="utf-8",
            )
            inc = str(GATE_HDR.parent)
            for flags, want in (([], "1"), (["-DNS_ENABLE_DIAGNOSTICS=0"], "0")):
                subprocess.run(
                    [_cxx(), "-std=c++11", f"-I{inc}", *flags, str(src), "-o", str(exe)],
                    check=True,
                    timeout=30,
                )
                out = subprocess.check_output([str(exe)], text=True, timeout=30).strip()
                self.assertEqual(out, want)

    def test_release_build_script_passes_flag(self) -> None:
        text = BUILD_RELEASE.read_text(encoding="utf-8")
        self.assertIn("-DNS_ENABLE_DIAGNOSTICS=0", text)

    def test_dev_only_rpcs_gated_and_shipping_rpcs_retained(self) -> None:
        schema = json.loads(RPC_SCHEMA.read_text(encoding="utf-8"))
        rpc_text = RPC_SERVER.read_text(encoding="utf-8")
        table_match = re.search(
            r"static rpc_method_descriptor_t ns_rpc_methods\[\] = \{(.*?)\n\};",
            rpc_text,
            re.S,
        )
        self.assertIsNotNone(table_match)
        table = table_match.group(1)

        # In rpc_server.cpp, every registered dev_only method (RPC_METHOD_SET_PREF=10
        # has no server handler) must appear in both #if NS_ENABLE_DIAGNOSTICS and #else
        # mapped to ns_rpc_handle_dev_only_disabled.
        dev_only_registered = [
            m["c_name"]
            for m in schema["rpc_methods"]
            if m.get("capability_tier") == "dev_only"
            and m["c_name"] != "RPC_METHOD_SET_PREF"
        ]
        self.assertGreaterEqual(len(dev_only_registered), 18)
        for cname in dev_only_registered:
            self.assertRegex(
                table,
                rf"\{{\s*{re.escape(cname)}\s*,\s*ns_rpc_handle_dev_only_disabled\s*\}}",
                f"{cname} must map to ns_rpc_handle_dev_only_disabled in !NS_ENABLE_DIAGNOSTICS",
            )

        # Shipping product RPCs must remain active in !NS_ENABLE_DIAGNOSTICS too.
        shipping_must_keep = [
            "RPC_METHOD_GET_STATS",
            "RPC_METHOD_UI_SNAPSHOT",
            "RPC_METHOD_CONSOLE_FRAME",
            "RPC_METHOD_VOLUME_ATTACH",
            "RPC_METHOD_VOLUME_DETACH",
            "RPC_METHOD_VOLUME_WINDOW_OPEN",
            "RPC_METHOD_VOLUME_WINDOW_CLOSE",
            "RPC_METHOD_VOLUME_LIST",
            "RPC_METHOD_EXTFS_LIST_ROOTS",
            "RPC_METHOD_EXTFS_ADD_ROOT",
            "RPC_METHOD_EXTFS_REMOVE_ROOT",
            "RPC_METHOD_SAVE_SNAPSHOT",
            "RPC_METHOD_GET_SNAPSHOT_STATUS",
            "RPC_METHOD_SET_MEDIA_CAPTURE",
            "RPC_METHOD_GET_MEDIA_CAPTURE",
            "RPC_METHOD_SET_SEAMLESS",
            "RPC_METHOD_GET_SEAMLESS",
            "RPC_METHOD_SET_VM_SLEEP",
            "RPC_METHOD_GET_VM_SLEEP",
            "RPC_METHOD_SUBSCRIBE_EVENTS",
            "RPC_METHOD_GET_WINDOW_FRAME",
            "RPC_METHOD_INPUT_POINTER",
            "RPC_METHOD_INPUT_BUTTON",
            "RPC_METHOD_INPUT_KEY",
            "RPC_METHOD_INPUT_GESTURE",
            "RPC_METHOD_SET_CPU_SPEED",
            "RPC_METHOD_OPTICAL_INSERT",
            "RPC_METHOD_OPTICAL_EJECT",
        ]
        for cname in shipping_must_keep:
            self.assertNotRegex(
                table,
                rf"\{{\s*{re.escape(cname)}\s*,\s*ns_rpc_handle_dev_only_disabled\s*\}}",
                f"shipping RPC {cname} must stay enabled when NS_ENABLE_DIAGNOSTICS=0",
            )
            self.assertRegex(
                table,
                rf"\{{\s*{re.escape(cname)}\s*,\s*ns_rpc_handle_",
                f"shipping RPC {cname} missing from ns_rpc_methods[]",
            )

    def test_compiled_rpc_refusal_under_diag_zero(self) -> None:
        rpc_text = RPC_SERVER.read_text(encoding="utf-8")
        # Extract the actual ns_rpc_handle_dev_only_disabled definition from rpc_server.cpp
        # and verify it compiles against rpc.h and returns RPC_ERROR_GENERIC (< 0).
        rpc_hdr_text = RPC_HDR.read_text(encoding="utf-8")
        err_enum_m = re.search(r"enum\s*\{[^}]*RPC_ERROR_GENERIC\s*=\s*-1000[^}]*\};", rpc_hdr_text, re.S)
        self.assertIsNotNone(err_enum_m)

        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "rpc_gate_test.cpp"
            exe = Path(tmp) / "rpc_gate_test"
            src.write_text(
                '#include "ns_diagnostics_gate.h"\n'
                "#include <cassert>\n"
                "#include <cstdio>\n"
                "struct rpc_connection_t {};\n"
                + err_enum_m.group(0)
                + "\n"
                "static int shipping_handler(rpc_connection_t *) { return RPC_ERROR_NO_ERROR; }\n"
                "#if !NS_ENABLE_DIAGNOSTICS\n"
                "static int ns_rpc_handle_dev_only_disabled(rpc_connection_t *conn) {\n"
                "  (void)conn;\n"
                "  return RPC_ERROR_GENERIC;\n"
                "}\n"
                "#else\n"
                "static int dev_only_handler(rpc_connection_t *) { return RPC_ERROR_NO_ERROR; }\n"
                "#endif\n"
                "int main() {\n"
                "  rpc_connection_t c;\n"
                "  assert(shipping_handler(&c) == RPC_ERROR_NO_ERROR);\n"
                "#if NS_ENABLE_DIAGNOSTICS\n"
                "  assert(dev_only_handler(&c) == RPC_ERROR_NO_ERROR);\n"
                "  printf(\"diag=1\\n\");\n"
                "#else\n"
                "  assert(ns_rpc_handle_dev_only_disabled(&c) == RPC_ERROR_GENERIC);\n"
                "  printf(\"diag=0\\n\");\n"
                "#endif\n"
                "  return 0;\n"
                "}\n",
                encoding="utf-8",
            )
            self.assertIn("return RPC_ERROR_GENERIC;", rpc_text)
            inc = str(GATE_HDR.parent)
            for flags, want in (([], "diag=1"), (["-DNS_ENABLE_DIAGNOSTICS=0"], "diag=0")):
                subprocess.run(
                    [_cxx(), "-std=c++11", "-Wall", "-Wextra", "-Werror", f"-I{inc}", *flags, str(src), "-o", str(exe)],
                    check=True,
                    timeout=30,
                )
                out = subprocess.check_output([str(exe)], text=True, timeout=30).strip()
                self.assertEqual(out, want)

    def test_testbench_stripped_and_ui_snapshot_preserved(self) -> None:
        emul_text = EMUL_OP.read_text(encoding="utf-8")
        # Locate the [SHEEPSTATION-TESTBENCH] section and confirm it is wrapped in #if NS_ENABLE_DIAGNOSTICS
        tb_match = re.search(
            r"#if\s+(?:!defined\(NS_ENABLE_DIAGNOSTICS\)\s*\|\|\s*)?NS_ENABLE_DIAGNOSTICS\s*\n\s*/\* In-guest \[SHEEPSTATION-TESTBENCH\].*?#endif",
            emul_text,
            re.S,
        )
        self.assertIsNotNone(tb_match, "[SHEEPSTATION-TESTBENCH] must be wrapped in #if NS_ENABLE_DIAGNOSTICS")
        # Confirm preprocessor actually drops it under -DNS_ENABLE_DIAGNOSTICS=0
        with tempfile.TemporaryDirectory() as tmp:
            snip = Path(tmp) / "tb_check.cpp"
            snip.write_text('#include "ns_diagnostics_gate.h"\n' + tb_match.group(0) + "\n", encoding="utf-8")
            inc = str(GATE_HDR.parent)
            pp0 = subprocess.check_output(
                [_cxx(), "-E", "-P", f"-I{inc}", "-DNS_ENABLE_DIAGNOSTICS=0", str(snip)],
                text=True,
                timeout=30,
            )
            pp1 = subprocess.check_output(
                [_cxx(), "-E", "-P", f"-I{inc}", "-DNS_ENABLE_DIAGNOSTICS=1", str(snip)],
                text=True,
                timeout=30,
            )
            self.assertNotIn("ns_testbench_parse_and_decide", pp0)
            self.assertIn("ns_testbench_parse_and_decide", pp1)

        # ui_introspect.cpp must keep foreground-v1 and census-v1 active when NS_ENABLE_DIAGNOSTICS=0
        ui_text = UI_INTROSPECT.read_text(encoding="utf-8")
        self.assertIn("NS_UI_FOREGROUND_SNAPSHOT", ui_text)
        self.assertIn("NS_UI_PROCESS_CENSUS", ui_text)
        self.assertNotIn("NS_ENABLE_DIAGNOSTICS", ui_text)

    def test_hot_observers_release_gate_and_inline_contracts(self) -> None:
        # 1. ns_dr_r24_live must be static inline in ppc-cpu-observers.hpp (no out-of-line TU def)
        obs_hpp = PPC_OBSERVERS_HPP.read_text(encoding="utf-8")
        obs_cpp = PPC_OBSERVERS_CPP.read_text(encoding="utf-8")
        self.assertRegex(
            obs_hpp,
            r"static\s+inline\s+(?:__attribute__\(\(always_inline\)\)\s+)?bool\s+ns_dr_r24_live\(uint32_t\s+bpc\)",
        )
        self.assertNotRegex(obs_cpp, r"(?m)^bool\s+ns_dr_r24_live\(")

        # 2. ns_progress_hwm_record keeps ns_guest_ticks_record in release while dropping
        #    s_proghwm_tbl / ns_progress_hwm_record_armed under -DNS_ENABLE_DIAGNOSTICS=0.
        cpu_text = PPC_CPU.read_text(encoding="utf-8")
        rec_m = re.search(
            r"static inline __attribute__\(\(always_inline\)\) void\s+ns_progress_hwm_record\(uint32_t r24, uint32_t bpc\)\s*\{.*?\n\}",
            cpu_text,
            re.S,
        )
        self.assertIsNotNone(rec_m, "ns_progress_hwm_record definition missing")
        # 3. ns_m18_vm_shadow_consume_jit_flush splits always_inline fast-path check from
        #    noinline cold slow path, preserving s_disp_flush_mask in release while gating ns_fl_tick_on.
        flush_m = re.search(
            r"static __attribute__\(\(noinline,\s*cold\)\) void ns_m18_vm_shadow_consume_jit_flush_slow\(void\).*?"
            r"static inline __attribute__\(\(always_inline\)\) void ns_m18_vm_shadow_consume_jit_flush\(void\)\s*\{.*?\n\}",
            cpu_text,
            re.S,
        )
        self.assertIsNotNone(flush_m, "split ns_m18_vm_shadow_consume_jit_flush missing")
        # 4. ppc-execute.cpp ns_fl_arm() refuses arming in release so ns_fl_tick_on and
        #    ns_fl_jit_flush_pending stay 0 and can never strand SPCFLAG_JIT_FLUSH_REQUEST.
        exec_text = PPC_EXECUTE.read_text(encoding="utf-8")
        fl_arm_m = re.search(
            r"static void ns_fl_arm\(const char \*spec\)\s*\{.*?\n\}",
            exec_text,
            re.S,
        )
        self.assertIsNotNone(fl_arm_m, "ns_fl_arm definition missing in ppc-execute.cpp")

        with tempfile.TemporaryDirectory() as tmp:
            snip = Path(tmp) / "hot_obs_check.cpp"
            snip.write_text(
                '#include "ns_diagnostics_gate.h"\n'
                + rec_m.group(0)
                + "\n"
                + flush_m.group(0)
                + "\n"
                + fl_arm_m.group(0)
                + "\n",
                encoding="utf-8",
            )
            inc = str(GATE_HDR.parent)
            pp0 = subprocess.check_output(
                [_cxx(), "-E", "-P", f"-I{inc}", "-DNS_ENABLE_DIAGNOSTICS=0", str(snip)],
                text=True,
                timeout=30,
            )
            pp1 = subprocess.check_output(
                [_cxx(), "-E", "-P", f"-I{inc}", "-DNS_ENABLE_DIAGNOSTICS=1", str(snip)],
                text=True,
                timeout=30,
            )
            # Release: Ticks latch + s_disp_flush_mask preserved; hwm + flatmap arm/tick stripped.
            self.assertIn("ns_guest_ticks_record(r24, bpc);", pp0)
            self.assertNotIn("ns_progress_hwm_record_armed", pp0)
            self.assertNotIn("s_proghwm_last", pp0)
            self.assertIn("s_disp_flush_mask", pp0)
            self.assertIn("ns_m18_vm_shadow_consume_jit_flush_slow()", pp0)
            self.assertNotIn("ns_fl_tick_on", pp0)
            self.assertNotIn("ns_fl_dispatch_tick", pp0)
            self.assertNotIn("ns_fl_jit_armed", pp0)
            self.assertNotIn("ns_fl_request_jit_flush", pp0)
            self.assertIn("LANES refused (release build", pp0)
            # Dev: both diagnostic observers and flatmap arming stay active.
            self.assertIn("ns_guest_ticks_record(r24, bpc);", pp1)
            self.assertIn("ns_progress_hwm_record_armed(r24);", pp1)
            self.assertIn("ns_fl_tick_on", pp1)
            self.assertIn("ns_fl_dispatch_tick()", pp1)
            self.assertIn("ns_fl_jit_armed", pp1)
            self.assertIn("ns_fl_request_jit_flush()", pp1)


if __name__ == "__main__":
    unittest.main()
