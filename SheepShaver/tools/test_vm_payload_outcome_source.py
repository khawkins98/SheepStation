#!/usr/bin/env python3
"""Structural firewall for the treatment-symmetric payload outcome owner."""

from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CPU = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
GLUE = (ROOT / "src/kpx_cpu/sheepshaver_glue.cpp").read_text()

owner = CPU[CPU.index("static inline void ns_vm_payload_outcome_poll"):
            CPU.index("#define NS_C5_PTCH_FPRINTF")]
prefix = CPU[CPU.index("static inline void ns_c5_postinit_semantic_prefix_poll"):
             CPU.index("static inline void ns_c5_postinit_semantic_tail_poll")]
arm = owner[:owner.index('extern "C" void ns_m18_vm_payload_outcome_dispatch')]
dispatch = owner[owner.index('extern "C" void ns_m18_vm_payload_outcome_dispatch'):]

# The arm is a positive, reachable exact +7782 case. It retains the FE06 zero
# result and stage-seven semantic authority without relying on the transient
# helper-return latch that is cleared earlier in the invocation.
for token in ("pc != s_c5_ptch_mp + 0x7782u",
              "s_c5_postinit_semantic_tail.stage != 7u",
              "!s_c5_postinit_semantic_tail.success",
              "s_vm_payload_outcome.arm(e)"):
    assert token in arm
assert "s_c5_fe06_helper_returned" not in arm
assert "s_c5_fe06_return_d0" not in arm

# Stages one/two and both authenticated provider-entry routes are also common;
# the checker body has no duplicate producer mutation that reduced can bypass.
for token in ("pc == s_c5_ptch_mp + 0x76ccu", "!= 0x3c00u",
              "pc == s_c5_ptch_mp + 0x76ecu", "!= 0x4e90u",
              "s_c5_postinit_semantic_state = 1",
              "s_c5_postinit_semantic_state = 2",
              "sp + 4u == s_c5_postinit_semantic_sp",
              "raw_r24 == provider + 0x4cu"):
    assert token in prefix
assert prefix.count("arm_provider_entry(") == 2
assert CPU.count("arm_provider_entry(") == 2
assert CPU.count("s_c5_postinit_semantic_state = 1") == 1
assert CPU.count("s_c5_postinit_semantic_state = 2") == 1

# Candidate checks and individual extent checks precede all guest reads.
assert arm.index("pc != s_c5_ptch_mp + 0x7782u") < arm.index("ns_c5_ptch_content_hash")
assert arm.index("frame_a6 != s_c5_postinit_payload_a6") < arm.index(
    "ns_c5_ptch_ram_extent(frame_a6, 12u)")
assert arm.index("frame_a6 != s_c5_postinit_payload_a6") < arm.index(
    "ns_c5_ptch_content_hash")
assert "s_vm_payload_outcome.ignore_nonowner(frame_a6, bpc)" in arm
assert arm.index("ns_c5_ptch_ram_extent(frame_a6, 12u)") < arm.index("ns_c5_ptch_be32(frame_a6)")
assert arm.index("ns_c5_ptch_ram_extent(saved_a6, 12u)") < arm.index("ns_c5_ptch_be32(saved_a6 + 4u)")
assert "s_vm_payload_outcome_polls = 0" in arm
assert arm.index("s_vm_payload_outcome.stage == NS_VM_PAYLOAD_IDLE") < arm.index(
    "++s_vm_payload_outcome_polls")

# All four engine locations use the common owner, and every call precedes the
# full/quiet/reduced C5 checker routing at that seam.
assert CPU.count("ns_vm_payload_outcome_poll(regs_ptr()") == 4
for pos in [i for i in range(len(CPU)) if CPU.startswith(
        "ns_vm_payload_outcome_poll(regs_ptr()", i)]:
    next_checker = CPU.find("ns_m18_c5_ptch_check(regs_ptr()", pos)
    assert next_checker != -1 and pos < next_checker
assert "ns_c5_postinit_semantic_tail_poll(r, bpc);" in arm
assert "if (s_vm_payload_outcome.stage >= NS_VM_PAYLOAD_RTS_FRAME)" in arm
assert "ns_m18_vm_payload_outcome_dispatch(bpc" in arm
decode = CPU[CPU.index("const bool c5_initial_receipt ="):
             CPU.index("} else if (__builtin_expect(ledger_exact_block")]
assert "const bool c5_outcome_receipt" in decode
assert "ns_vm_payload_outcome_pending()" in decode
assert "c5_postinit_receipt || c5_epilogue_receipt ||" in decode
assert CPU.count("ns_c5_postinit_semantic_tail_poll(regs_ptr()") == 0

# Ambient nested work is off-domain: only a finite epilogue/dispatch candidate
# advances the horizon. Cached/JIT block hooks are independently gated before
# the giant diagnostic bundle, while decode-cache exact stepping is not kept
# alive indefinitely for stages 1-8.
assert "const bool epilogue_candidate" in arm
assert arm.index("if (!epilogue_candidate) return;") < arm.index(
    "++s_vm_payload_outcome_polls")
assert "const bool dispatch_candidate" in dispatch
assert dispatch.index("if (!dispatch_candidate) return;") < dispatch.index(
    "++s_vm_payload_outcome_polls")
assert "ns_vm_payload_observer_pending" not in CPU
state_source = (ROOT / "src/Unix/vm_payload_outcome_state.h").read_text()
assert "last_step_valid && last_step_duplicate_adjacent" in state_source
assert "raw_r24 != last_step.raw_r24" in state_source
assert "last_step_duplicate_adjacent = 0" in state_source
assert "last_step_duplicate_adjacent = 1" in state_source
for detail in ("RAW_R24", "OPCODE", "A6", "A7", "WORD2", "WORD4",
               "STACK_WORD"):
    assert f"NS_VM_PAYLOAD_DETAIL_{detail}" in state_source
assert "return refuse_step_mismatch(e)" in state_source
assert arm.index("s_vm_payload_outcome.observe_raw(raw_r24)") < arm.index(
    "if (!epilogue_candidate) return;")
cached_hook_call = "if (__builtin_expect(ns_vm_payload_cached_hook_armed(), false))"
assert CPU.count(cached_hook_call) == 2
for pos in [i for i in range(len(CPU)) if CPU.startswith(cached_hook_call, i)]:
    prior_if = CPU.rfind("if (__builtin_expect(", 0, pos)
    next_bundle = CPU.find("const bool block_observers", pos)
    assert prior_if != -1 and next_bundle != -1 and pos < next_bundle

# Native glue forwards raw state at the common seam; the owner alone performs
# guarded r24-2 canonicalization and bounded frame/opcode reads.
hook = GLUE[GLUE.index('extern "C" void ns_m18_dispatch_trace'):
            GLUE.index("static int s_vm_payload_return_receipt_enabled")]
assert "ns_m18_vm_payload_outcome_dispatch(site_pc" in hook
assert hook.index("ns_m18_vm_payload_outcome_dispatch") < hook.index(
    "ns_m18_vm_payload_return_dispatch")
assert "raw_r24 < 2u" in dispatch
assert "const uint32_t canonical_pc = raw_r24 - 2u" in dispatch
assert dispatch.index("ns_c5_ptch_ram_extent(r1, 4u)") < dispatch.index(
    "ns_c5_ptch_be32(r1)")
assert dispatch.index("ns_c5_ptch_ram_extent(canonical_pc, 2u)") < dispatch.index(
    "ns_c5_fetch_be16(ns_m18_natmem_emu_base, canonical_pc)")

# The former checker-local consumers and arm are retired. Compatibility fields
# may only be assigned in the single owner's dispatch adapter.
assert "ns_m18_vm_payload_return_receipt_arm(frame_a6" not in CPU
assert '"[C5-PTCH] VM-RESULT' not in CPU
assert "fmap1=SEPARATE-STOPPED-DISK-AUTHORITY" in CPU
for token in ("reject_from_stage=%u", "reject_reason=%u", "reject_observed=%08x",
              "reject_expected=%08x", "reject_detail=%u",
              "ignored_nonowners=%u", "last_nonowner_a6=%08x",
              "last_nonowner_bpc=%08x"):
    assert token in CPU
assert CPU.count("s_vm_payload_outcome.expire()") == 2
for reason in ("NS_VM_PAYLOAD_REJECT_PAYLOAD_EXTENT",
               "NS_VM_PAYLOAD_REJECT_PAYLOAD_HASH",
               "NS_VM_PAYLOAD_REJECT_ARM_EXTENT",
               "NS_VM_PAYLOAD_REJECT_STEP_EXTENT",
               "NS_VM_PAYLOAD_REJECT_DISPATCH_EXTENT"):
    assert reason in CPU
for forbidden in ("WriteMac", "vm_write", "set_spcflags", "trigger_exception",
                  "deliver_pending", "execute("):
    assert forbidden not in owner

print("vm payload outcome source: PASS")
