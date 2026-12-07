#!/usr/bin/env python3
"""Offline source contract for the diagnostic-only ATI mode transaction probe."""

import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
VIDEO = (ROOT / "src/video.cpp").read_text(errors="replace")
CPU = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text(errors="replace")
RPC_SERVER = (ROOT / "src/Unix/rpc_server.cpp").read_text(errors="replace")
SDL = (ROOT.parent / "shared/SDL/video_sdl3.cpp").read_text(errors="replace")


class AtiModeContractProbeCase(unittest.TestCase):
    def test_host_provenance_brackets_only_the_display_manager_call(self):
        enter = VIDEO.index("dm_probe_snapshot.active = 1;")
        call = VIDEO.index("Execute68k(proc_area, &r);", enter)
        leave = VIDEO.index("dm_probe_snapshot.active = 0;", call)
        self.assertLess(enter, call)
        self.assertLess(call, leave)

    def test_diagnostic_id_requires_the_read_only_positive_control(self):
        start = VIDEO.index('getenv("NS_DM_DIAGNOSTIC_ID")')
        end = VIDEO.index("servicing = true;", start)
        override = VIDEO[start:end]
        self.assertIn('getenv("NS_M18_ATI_MODE_CENSUS")', override)
        self.assertIn("this is not an ATI mode mapping", override)

    def test_every_ndrv_phase_is_immediate_and_carries_context(self):
        self.assertIn('ns_m18_ati_switch_phase("entry", e);', CPU)
        self.assertIn('ns_m18_ati_switch_phase("crtc-resolved", e);', CPU)
        self.assertIn('ns_m18_ati_switch_phase("return", e);', CPU)
        phase = CPU[CPU.index("static void ns_m18_ati_switch_phase"):
                    CPU.index("static void ns_m18_ati_mode_census_capture")]
        for field in ("origin=%s", "tx=%llu", "mode=%u", "data=%08x",
                      "page=%u", "lr=%08x", "sp=%08x", "toc=%08x"):
            self.assertIn(field, phase)
        self.assertIn("fflush(stderr);", phase)

    def test_rpc_uses_a_separate_fail_closed_diagnostic_arm(self):
        handler = RPC_SERVER[RPC_SERVER.index("static int ns_rpc_handle_display_size"):
                             RPC_SERVER.index("#endif", RPC_SERVER.index("static int ns_rpc_handle_display_size"))]
        self.assertIn("VideoArmDiagnosticDMTransaction()", handler)
        self.assertIn("if (diagnostic == 0)", handler)
        self.assertIn("VideoRequestDynamicMode", handler)
        arm = VIDEO[VIDEO.index("int VideoArmDiagnosticDMTransaction"):
                    VIDEO.index("// DMSetDisplayMode", VIDEO.index("int VideoArmDiagnosticDMTransaction"))]
        self.assertIn('getenv("NS_M18_ATI_MODE_CENSUS")', arm)
        self.assertIn('getenv("NS_DM_DIAGNOSTIC_DEPTH")', arm)
        self.assertIn("return -1", arm)

    def test_one_shot_waits_for_validated_live_ati_and_consumes_once(self):
        start = VIDEO.index("static void service_dynamic_mode(bool from_checkload, uint32 caller_a5)\n{")
        service = VIDEO[start:start + 5000]
        self.assertIn("diagnostic_ati_live.load", service)
        self.assertIn("compare_exchange_strong", service)
        self.assertIn("DM_DIAGNOSTIC_CONSUMED", service)
        self.assertIn("call_dm_set_display_mode", service)
        self.assertLess(service.index("DM_DIAGNOSTIC_CONSUMED"),
                        service.index("call_dm_set_display_mode"))
        notify = SDL.index("VideoNotifyNativeAtiLive();")
        validated = SDL.index("s_ati_native_scanout_active = true;")
        self.assertGreater(notify, validated)

    def test_one_shot_publishes_operands_before_armed_state(self):
        arm = VIDEO[VIDEO.index("int VideoArmDiagnosticDMTransaction"):
                    VIDEO.index("// DMSetDisplayMode", VIDEO.index("int VideoArmDiagnosticDMTransaction"))]
        reserve = arm.index("expected, DM_DIAGNOSTIC_ARMING")
        store_id = arm.index("diagnostic_dm_id.store", reserve)
        store_depth = arm.index("diagnostic_dm_depth.store", store_id)
        publish = arm.index("diagnostic_dm_state.store(DM_DIAGNOSTIC_ARMED", store_depth)
        self.assertLess(reserve, store_id)
        self.assertLess(store_id, store_depth)
        self.assertLess(store_depth, publish)
        self.assertIn("std::memory_order_release", arm[publish:publish + 160])


if __name__ == "__main__":
    unittest.main()
