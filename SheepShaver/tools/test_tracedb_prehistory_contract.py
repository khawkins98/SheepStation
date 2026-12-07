#!/usr/bin/env python3
"""Source contract for the independent frozen JIT TraceDB prehistory ring."""

from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HEADER = (ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/arena_tracedb.h").read_text()
JIT = (ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp").read_text()

for token in (
    'getenv("NS_M18_TRACEDB_JIT_PREHISTORY")',
    'getenv("NS_M18_TRACEDB_JIT_PREHISTORY_REGIONS")',
    'getenv("NS_M18_TRACEDB_JIT_PREHISTORY_CAP")',
    "NS_M18_TRACEDB_JIT_PREHISTORY_MAX_REGIONS = 8",
    "arena_prehistory_freeze(true, true)",
    "s_arena_prehistory_accepting",
    "s_arena_prehistory_inflight",
    "s_arena_prehistory_later_resets++",
    "namespace=JIT-inline-prehistory",
    "arena_prehistory_crash_drain",
    "ppc_jit_tracedb_crash_flush",
):
    assert token in HEADER, token

# The sidecar parses and allocates on its own. It must not inherit the primary
# region set, PC filter, capacity, or a copy of the primary stream.
arm_start = HEADER.index("static int arena_prehistory_armed")
arm_end = HEADER.index("/* Parse-once arm check.", arm_start)
arm = HEADER[arm_start:arm_end]
for token in (
    "s_arena_prehistory_region_lo",
    "s_arena_prehistory_region_hi",
    "s_arena_prehistory_cap = cap",
    "calloc(",
    "s_arena_prehistory_accepting = 1u",
):
    assert token in arm, token
for forbidden in (
    "g_arena_cap",
    "s_arena_region_lo",
    "s_arena_pc_filter",
    "arena_stlog_armed()",
):
    assert forbidden not in arm, forbidden
for retired in (
    "arena_prehistory_intersects",
    "s_arena_prehistory_source_head",
    "s_arena_prehistory_source_generation",
    "destination[5]",
    "copy_overflow",
):
    assert retired not in HEADER, retired

# Freeze publishes accepting=false before waiting for admitted generated stores.
freeze_start = HEADER.index("static void arena_prehistory_freeze")
freeze_end = HEADER.index('extern "C" bool ppc_jit_tracedb_status', freeze_start)
freeze = HEADER[freeze_start:freeze_end]
assert freeze.index("__ATOMIC_RELEASE") < freeze.index("s_arena_prehistory_inflight")
assert "__ATOMIC_ACQUIRE" in freeze
assert "first-window-reset" in freeze
assert '"COMPLETE" : "INCOMPLETE"' in freeze

# Freeze precedes, but does not replace or reorder, the established primary
# reset and authentic generation increment used by action-local interval joins.
reset_start = HEADER.index('extern "C" bool ppc_jit_tracedb_reset_window')
reset_end = HEADER.index('extern "C" bool ppc_jit_tracedb_match', reset_start)
reset = HEADER[reset_start:reset_end]
freeze_at = reset.index("arena_prehistory_freeze(true, true)")
head_at = reset.index("__atomic_store_n(&g_arena_head, 0u")
overflow_at = reset.index("__atomic_store_n(&s_arena_overflow, 0u")
generation_at = reset.index("__atomic_add_fetch(&s_arena_generation, 1u")
assert freeze_at < head_at < overflow_at < generation_at

# Generated direct append protocol: enter in-flight before acquire-checking
# admission, reject wrapping spans, test overlap, then publish fields before
# the independent local head. Every entered path decrements in-flight. This
# ordering closes the false-zero gap that exists if acceptance is checked first.
emit_start = JIT.index("static void emit_arena_prehistory_append")
emit_end = JIT.index("static void emit_arena_stlog", emit_start)
emit = JIT[emit_start:emit_end]
for token in (
    "0x88DFFC00",       # LDAR W accepting
    "0xC85FFC00",       # LDAXR X inflight
    "0xC800FC00",       # STLXR X inflight
    "0x100000000ull",   # no-wrap exclusive end
    "s_arena_prehistory_region_hi",
    "s_arena_prehistory_region_lo",
    "s_arena_prehistory_head",
    "s_arena_prehistory_cap",
    "s_arena_prehistory_ring",
    "s_arena_prehistory_overflow",
    "0xC89FFC00",       # STLR X local head/overflow
    "atomic_add_inflight(false)",
):
    assert token in emit, token
assert emit.index("atomic_add_inflight(true)") < emit.index("s_arena_prehistory_accepting")
assert emit.index("a64_str_w_imm(RTMP3, 1, 16)") < emit.index("0xC89FFC00")
for forbidden in ("pthread_", "mutex", "fprintf", "fwrite", "emit_call"):
    assert forbidden not in emit, forbidden

# One logical-value snapshot feeds either logger. With both flags absent the
# old early return remains before logger instructions are emitted.
primary_start = JIT.index("static void emit_arena_stlog", emit_end)
primary_end = JIT.index("static ", primary_start + len("static void emit_arena_stlog"))
combined = JIT[primary_start:primary_end]
combined_flat = " ".join(combined.split())
for token in (
    "const bool primary",
    "const bool prehistory",
    "!primary && !prehistory",
    "emit_arena_prehistory_append(sz)",
):
    assert token in combined, token
for token in (
    "s_arena_state == 1 && s_arena_pc_filter",
    "s_arena_prehistory_state == -1",
    "!arena_stlog_pc_allowed(s_arena_compile_pc)",
):
    assert token in combined_flat, token

# Sidecar is a separate namespace: primary status/match/range APIs do not read it.
api_bounds = (
    ("ppc_jit_tracedb_status", 'extern "C" bool ppc_jit_tracedb_reset_window'),
    ("ppc_jit_tracedb_match", 'extern "C" bool ppc_jit_tracedb_range_count'),
    ("ppc_jit_tracedb_range_count", "static void arena_stlog_drain"),
)
for api, next_symbol in api_bounds:
    start = HEADER.index(f'extern "C" bool {api}')
    end = HEADER.index(next_symbol, start)
    assert "s_arena_prehistory_ring" not in HEADER[start:end]

# Offline truth rule model. A full dword can be compared directly only when the
# last effective write is exactly aligned/full; partials need all four bytes.
def classify(cell, writes):
    overlaps = [w for w in writes if w[0] < cell + 4 and w[0] + w[2] > cell]
    if not overlaps:
        return "fallback"
    last = overlaps[-1]
    if last[0] == cell and last[2] == 4:
        return "exact"
    covered = set()
    for addr, _value, size in overlaps:
        covered.update(range(max(addr, cell), min(addr + size, cell + 4)))
    return "reconstruct" if covered == set(range(cell, cell + 4)) else "unknown"

assert classify(0x1000, []) == "fallback"
assert classify(0x1000, [(0x1000, 0x12345678, 4)]) == "exact"
assert classify(0x1000, [(0x1000, 0x1234, 2)]) == "unknown"
assert classify(0x1000, [(0x1000, 0x1234, 2), (0x1002, 0x5678, 2)]) == "reconstruct"

print("PASS: direct JIT prehistory ring is independent, frozen, published, and namespace-safe")
