#!/usr/bin/env python3
"""SOURCE-SHAPE (structural) guard: the VM-activation ledger hook precedence.

A green result certifies only that the ledger seams are still present in
`ppc-cpu.cpp` in the stated order. It does NOT certify that any of them
executes, is reached on a boot arm, or records a correct word -- a seam
wrapped in `if (false)` passes this file unchanged. See `ns_source_shape`
and `docs/DIAGNOSTICS.md`, "Source-shape (structural) tests".
"""

from ns_source_shape import banner, load, passed

NAME = "vm activation ledger hook precedence"
SOURCE = load("src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp")
banner(NAME, SOURCE)

block = SOURCE.between("const bool ledger_exact_block =",
                       "} else if (__builtin_expect(ledger_exact_block")
block.require("c5_payload_observer || ledger_exact_block",
              "C5's higher-priority exact loop must retain the activation-ledger seam")
block.require_count("ns_vm_activation_observe_exact(", 1,
                    "the shared C5/decode loop must feed each instruction "
                    "through one ledger seam")
block.require("ledger_exact_block || stack_transition_observer")
block.require("pc() != ipc + 4",
              "ledger exact stepping must stop after a taken branch/fault, "
              "not execute stale tail")

fallback = SOURCE.between("} else if (__builtin_expect(ledger_exact_block", "} else {")
fallback.require("dtrace_probe_instr(ipc)",
                 "the ordinary exact-instruction lane must feed the common "
                 "ledger observer")

canonical = SOURCE.between("do_instruction_jit:", "do_interpret:")
canonical.require_order(
    "guest_instruction_jit_live_begin()",
    "GuestInstructionJitLiveEntryStatus::EntryCompleted",
    "ns_vm_activation_observe_exact(this, fetch_pc, NS_VM_ACT_HOOK_JIT_ENTRY)",
    "ppc_jit_aarch64_compile_canonical(fetch_pc",
    "compiled.block.code)(regs_ptr())",
    why="canonical ledger feed must follow authenticated live begin and "
        "precede compile/execute")
# MEASURED, #1307: the canonical region carries TWO `fetch_pc` ledger feeds --
# one on the IJIT cached-block-hit lane (which bypasses
# `guest_instruction_jit_live_begin()` entirely) and one immediately after
# `EntryCompleted` on the authenticated compile lane. The pre-#1307 raw-substring
# form of this file asserted `== 1` and PASSED, because the cached-lane call is
# line-wrapped (`..., fetch_pc,\n\t...NS_VM_ACT_HOOK_JIT_ENTRY);`) and the exact
# byte match could not see it. That was a false green: the stated invariant did
# not hold and the test said nothing. This pins the measured count as a ratchet
# (a third feed fails) and pins the one-feed rule where it is actually claimed --
# on the authenticated lane. It deliberately does NOT adjudicate whether two
# feeds is the right design; that is a code question, not a source-shape one.
canonical.require_count(
    "ns_vm_activation_observe_exact(this, fetch_pc, NS_VM_ACT_HOOK_JIT_ENTRY)", 2,
    "canonical region: cached-hit lane + authenticated lane, and no third feed")
authenticated = canonical.after("guest_instruction_jit_live_begin()")
authenticated.require_count(
    "ns_vm_activation_observe_exact(this, fetch_pc, NS_VM_ACT_HOOK_JIT_ENTRY)", 1,
    "canonical immediate-use entry must feed the ledger exactly once")

fault = canonical.between("guest_instruction_jit_live_begin()",
                          "GuestInstructionJitLiveEntryStatus::EntryCompleted")
fault.forbid("ns_vm_activation_observe_exact(this, fetch_pc",
             "fault-at-entry may not forge a pre-exec ledger word")

passed(NAME)
