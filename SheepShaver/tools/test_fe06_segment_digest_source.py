#!/usr/bin/env python3
"""Source firewall for the passive FE06 path locator and symmetric receipt close."""

from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CPU = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
STATE = (ROOT / "src/Unix/fe06_segment_digest_state.h").read_text()

poll = CPU[CPU.index("static inline void ns_fe06_symmetric_poll"):
           CPU.index("static uint64_t s_c5_provider_status_boundary_hits")]
assert poll.count("s_c5_fe06_helper_receipt.accept_return") == 1
assert poll.count("s_c5_fe06_helper_receipt.accept_entry") == 1
assert poll.count("ns_c5_ptch_be32") == 3
for forbidden in ("fprintf", "printf", "getenv", "vm_read", "WriteMac",
                  "vm_write", "spcflags", "delay", "replay"):
    assert forbidden not in poll

outcome = CPU.index("const bool c5_outcome_sample")
interp = CPU[CPU.rfind("if (ns_dr_r24_live", 0, outcome):
             CPU.index("if (c5_outcome_sample && !c5_scope)")]
assert interp.index("ns_fe06_symmetric_poll") < interp.index("const bool c5_outcome_sample")

mode = CPU[CPU.index("if (c5_scope) {"):
           CPU.index("if (s_c5_payload_epilogue_observer_armed) {",
                     CPU.index("if (c5_scope) {") + 1)]
assert "ns_fe06_symmetric_poll" not in mode
assert "ns_m18_c5_ptch_check" in mode and "ns_c5_interp_cost_check" in mode

assert CPU.count("s_c5_fe06_helper_receipt.accept_return") == 1
assert CPU.count("s_c5_fe06_helper_receipt.accept_entry") == 1
assert CPU.count("ns_fe06_symmetric_poll(regs_ptr()") == 4
assert "NS_M18_FE06_SEGMENT_DIGEST" in CPU
assert "locator=PATH-ONLY" in CPU and "collision-caveat=FNV1A64" in CPU
assert "event-source=canonical-JIT-block/cached-block/uncached-instruction" in CPU
assert "s_c5_fe06_entry_pc, s_c5_fe06_entry_sp" in CPU
assert "s_c5_fe06_return_pc, s_c5_fe06_return_sp" in CPU
assert "NS_FE06_DIGEST_PREFIX_EVENTS +" in STATE
assert "NS_FE06_DIGEST_SEGMENT_EVENTS * NS_FE06_DIGEST_SEGMENTS" in STATE
assert "if (freeze != NS_FE06_DIGEST_LIVE)" in STATE
print("fe06 segment digest source: PASS")
