#!/usr/bin/env python3
"""Pin the postpublication handoff out of the A64 legacy fast dispatcher."""

from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
SOURCE = (ROOT / "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()


fast_comment = SOURCE.index(
    "Fast dispatch: if next PC is already in JIT cache")
# #2927 WP5 C1 moved the force-interpret block (the old end anchor) into the
# cold observer lambda; the fast edge's lookup and compile now end where the
# second observer-mask read hands off to it.
fast_end = SOURCE.index("if (dobs_site2(", fast_comment)
fast = SOURCE[fast_comment:fast_end]

flush = fast.index("ns_m18_vm_shadow_consume_jit_flush();")
route = fast.index("guest_instruction_jit_live_route_enabled()")
arena = fast.index("!ns_m18_instruction_arena_pc((uint32)pc())", route)
lookup = fast.index("ppc_jit_aarch64_lookup_fast(pc())")
compile_ = fast.index("ppc_jit_aarch64_compile(pc()", lookup)

# Publication invalidates the old cache, then the same long-lived execute()
# invocation must choose canonical fetch before either legacy cache operation.
assert flush < route < arena < lookup < compile_
assert fast.count("guest_instruction_jit_live_route_enabled()") == 1
assert fast.count("goto do_instruction_jit;") == 1

# The latch must remain a conditional handoff.  An unconditional jump here
# would change the default/prepublication JIT path and strand the DR arena.
handoff = fast[route:lookup]
assert "&&" in handoff
assert "!ns_m18_instruction_arena_pc((uint32)pc())" in handoff

print("PASS: A64 fast dispatch re-samples canonical route after flush")
