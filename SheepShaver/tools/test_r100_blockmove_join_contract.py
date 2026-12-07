#!/usr/bin/env python3
"""Fail-closed source contract for the default-off R100 BlockMove late join."""

from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
CPU = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
TRACE = (ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/arena_tracedb.h").read_text()
JIT = (ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.h").read_text()
MAIN_H = (ROOT / "src/include/main.h").read_text()
MAIN = (ROOT / "src/Unix/main_unix.cpp").read_text()


def require(text: str, needle: str) -> None:
    assert needle in text, needle


for token in (
    'getenv("NS_M18_R100_BLOCKMOVE_JOIN")',
    "NS_R100_BLOCKMOVE_CALLS = 65536u",
    "NS_R100_BLOCKMOVE_STACK = 16u",
    "NS_R100_BLOCKMOVE_DYNAMIC_CALLS = 65536u",
    "NS_R100_BLOCKMOVE_DYNAMIC_STACK = 16u",
    "NS_R100_BLOCKMOVE_DYNAMIC_TOMBSTONES = 16u",
    "NS_R100_BLOCKMOVE_DYNAMIC_LRS = 64u",
    "NS_R100_BLOCKMOVE_ENTRY = 0x500f4e20u",
    "NS_R100_BLOCKMOVE_RETURN = 0x500f4df0u",
    "NS_R100_BLOCKMOVE_CAPTURE_LO = 0x11200000u",
    "NS_R100_BLOCKMOVE_CAPTURE_HI = 0x11600000u",
    "NS_R100_BLOCKMOVE_WRITER0 = 0x500f5104u",
    "NS_R100_BLOCKMOVE_WRITER1 = 0x500f5108u",
    "NS_R100_BLOCKMOVE_WRITER2 = 0x500f510cu",
    "NS_R100_BLOCKMOVE_WRITER3 = 0x500f5110u",
    "ns_m18_r100_blockmove_join",
    "ns_r100_blockmove_call_proves",
    "ns_r100_alias_join_exact",
    "call.action_id <= candidate.action_id",
    "!call.async_child && !call.has_child",
    "invocation_matches == 1u",
    "mapped == eligible && ambiguous == 0u",
    "call.trace_generation == current_generation",
    "candidate.trace_generation == current_generation",
    "ppc_jit_tracedb_range_count(top.trace_begin, ledger.jit_store_next",
    "ppc_jit_tracedb_range_count(last_call.trace_end, ledger.jit_store_next",
    "[R100-BLOCKMOVE-JOIN] SUMMARY",
    "[R100-BLOCKMOVE-JOIN-LOSS]",
    "[R100-BLOCKMOVE-JOIN-REJECT]",
    "[R100-BLOCKMOVE-JOIN-REJECT-RETURN]",
    "[R100-BLOCKMOVE-JOIN-ABI-REJECT]",
    '"ledger", "action0", "generation0", "capacity", "saturation", "overflow"',
    '"lr-mismatch", "abi-range"',
    '"zero-bytes", "source-wrap", "destination-wrap", "forward-overlap"',
    '"source-range", "destination-range"',
    "struct ns_r100_blockmove_reject_tombstone",
    "struct ns_r100_blockmove_abi_reject_exemplar",
    "ns_r100_blockmove_reject_tombstone_push",
    "ns_r100_blockmove_reject_tombstone_consume",
    "s_r100_blockmove_rejected_returns++",
    "last_call.token == s_r100_blockmove_completed_token",
    "event == s_r100_blockmove_completed_event + 1u",
    "s_r100_blockmove_completed_event = event",
):
    require(CPU, token)

# Exact-PC observations are the positive control for the observer itself. They
# must happen before the ledger and ABI gates that decide whether a call can be
# admitted to provenance.
observer_start = CPU.index(
    "static inline void ns_m18_r100_blockmove_join(powerpc_registers"
)
observer_end = CPU.index("/* Keep the always-on record sequence exact", observer_start)
observer = CPU[observer_start:observer_end]
ledger_gate = observer.index("NSATIRepaintLedgerGetState")
assert observer.index("s_r100_blockmove_raw_entry_hits++") < ledger_gate
assert observer.index("s_r100_blockmove_raw_return_hits++") < ledger_gate

# Every policy-rejected public-ABI entry gets a bounded tombstone. Its return is
# consumed before either the return-side reject gate or empty-stack loss logic,
# but only for the exact SP/action/generation identity and consecutive event.
policy_reject = observer.index("if (reject_mask)")
abi_reject = observer.index("if (abi_reject_mask)")
for reject_at in (policy_reject, abi_reject):
    reject_body = observer[reject_at:observer.index("return;", reject_at) + len("return;")]
    require(reject_body, "ns_r100_blockmove_reject_tombstone_push")
require(
	observer[policy_reject:abi_reject],
	"pc == NS_R100_BLOCKMOVE_ENTRY && r->lr == NS_R100_BLOCKMOVE_RETURN",
)
consume_at = observer.index("ns_r100_blockmove_reject_tombstone_consume")
empty_return_at = observer.index("if (!s_r100_blockmove_depth)")
return_binding_loss_at = observer.index(
    "ns_r100_blockmove_loss(NS_R100_BLOCKMOVE_LOSS_RETURN_BINDING)",
    empty_return_at,
)
assert consume_at < policy_reject < empty_return_at < return_binding_loss_at

tombstone_consume_start = CPU.index(
    "static bool ns_r100_blockmove_reject_tombstone_consume"
)
tombstone_consume_end = CPU.index(
    "static bool ns_r100_blockmove_call_proves", tombstone_consume_start
)
tombstone_consume = CPU[tombstone_consume_start:tombstone_consume_end]
for identity in (
    "tombstone.sp != r->gpr[1]",
    "tombstone.action_id != ledger.action_id",
    "tombstone.trace_generation != ledger.jit_store_generation",
    "event != tombstone.entry_event + 1u",
):
    require(tombstone_consume, identity)

# ABI-range rejection remains one umbrella policy event while retaining all six
# failed predicates and the first concrete operands for each subreason.
for reason in (
    "NS_R100_BLOCKMOVE_ABI_ZERO_BYTES",
    "NS_R100_BLOCKMOVE_ABI_SOURCE_WRAP",
    "NS_R100_BLOCKMOVE_ABI_DESTINATION_WRAP",
    "NS_R100_BLOCKMOVE_ABI_FORWARD_OVERLAP",
    "NS_R100_BLOCKMOVE_ABI_SOURCE_RANGE",
    "NS_R100_BLOCKMOVE_ABI_DESTINATION_RANGE",
):
    require(CPU, reason)
for exemplar_field in (
    "first.event = event",
    "first.action_id = ledger.action_id",
    "first.trace_generation = ledger.jit_store_generation",
    "first.sp = r->gpr[1]",
    "first.source = r->gpr[3]",
    "first.destination = r->gpr[4]",
    "first.bytes = r->gpr[5]",
):
    require(CPU, exemplar_field)

# Tombstones explain rejected continuations; they must not relax or strengthen
# the established global provenance verdict.
valid_start = CPU.index("const bool valid = alias_valid", CPU.index("static void ns_r100_blockmove_summary"))
valid_end = CPU.index(";", valid_start)
valid_expr = CPU[valid_start:valid_end]
for original_gate in (
    "s_r100_blockmove_entry_hits",
    "s_r100_blockmove_return_hits",
    "s_r100_blockmove_depth == 0u",
    "s_r100_blockmove_lost == 0u",
    "mapped == eligible",
    "ambiguous == 0u",
):
    require(valid_expr, original_gate)
for diagnostic_only in (
    "s_r100_blockmove_rejected_returns",
    "s_r100_blockmove_reject_depth",
    "s_r100_blockmove_abi_reject_counts",
    "census_owned",
    "census_excluded",
    "census_unknown",
    "wrapper_result",
    "s_r100_blockmove_dynamic_call_total",
    "s_r100_blockmove_dynamic_lost",
    "ns_r100_blockmove_dynamic_join_summary",
):
    assert diagnostic_only not in valid_expr

# The dynamic-LR frontier shares the existing BlockMove arm. It observes only
# non-wrapper calls whose destination intersects the bounded repaint band, and
# must run before the fixed observer's exact-PC filter returns.
assert 'getenv("NS_M18_R100_BLOCKMOVE_DYNAMIC")' not in CPU
for token in (
    "struct ns_r100_blockmove_dynamic_pending",
    "struct ns_r100_blockmove_dynamic_call",
    "struct ns_r100_blockmove_dynamic_tombstone",
    "static bool ns_r100_blockmove_dynamic_observe",
    "r->lr != NS_R100_BLOCKMOVE_RETURN",
    "(uint64)destination < NS_R100_BLOCKMOVE_CAPTURE_HI",
    "destination_end > NS_R100_BLOCKMOVE_CAPTURE_LO",
    "s_r100_blockmove_dynamic_call_total >=",
    "NS_R100_BLOCKMOVE_DYNAMIC_CALLS",
    "s_r100_blockmove_dynamic_depth >= NS_R100_BLOCKMOVE_DYNAMIC_STACK",
    "s_r100_blockmove_dynamic_highwater",
    "s_r100_blockmove_dynamic_tombstone_highwater",
    "s_r100_blockmove_dynamic_histogram(r->lr)",
    "s_r100_blockmove_dynamic_loss_counts",
    "[R100-BLOCKMOVE-DYNAMIC] SUMMARY",
    "[R100-BLOCKMOVE-DYNAMIC-LOSS]",
    "[R100-BLOCKMOVE-DYNAMIC-LR]",
    "[R100-BLOCKMOVE-DYNAMIC-OBSERVED-LR]",
    "[R100-BLOCKMOVE-DYNAMIC-REPLAY]",
):
    require(CPU, token)

dynamic_start = CPU.index("static bool ns_r100_blockmove_dynamic_observe")
dynamic_end = CPU.index("static void ns_r100_blockmove_dynamic_summary", dynamic_start)
dynamic_observer = CPU[dynamic_start:dynamic_end]
require(dynamic_observer, "pc == s_r100_blockmove_dynamic_stack[")
require(dynamic_observer, "].lr")
for identity in (
    "pending.sp != r->gpr[1]",
    "pending.action_id != ledger.action_id",
    "pending.trace_generation != ledger.jit_store_generation",
):
    require(dynamic_observer, identity)
for forbidden in (
    "pending.source != r->gpr[3]",
    "pending.destination != r->gpr[4]",
    "pending.bytes != r->gpr[5]",
    "t.source == r->gpr[3]",
    "t.destination == r->gpr[4]",
    "t.bytes == r->gpr[5]",
):
    assert forbidden not in dynamic_observer

# The latest completion is eligible only in the immediately contiguous observer
# epoch. Any intervening entry or identity mismatch expires it as a non-loss
# stale-PC collision; only an adjacent candidate's query/overlap failure is loss.
for token in (
    "s_r100_blockmove_dynamic_tombstones[0]",
    "s_r100_blockmove_dynamic_tombstone_count = 1u",
    "event != t.return_event + 1u",
    "t.trace_end <= ledger.jit_store_next",
    "t.destination, t.bytes",
    "overlaps == 0u",
    "t.return_event = event",
    "s_r100_blockmove_dynamic_stale_pc++",
    "NS_R100_BMD_REPLAY_ADJACENCY",
    "NS_R100_BMD_REPLAY_RANGE_QUERY",
    "NS_R100_BMD_REPLAY_OVERLAP",
    "s_r100_blockmove_dynamic_tombstone_count = 0u",
):
    require(CPU, token)

assert "fprintf(stderr, \"[R100-BLOCKMOVE-DYNAMIC-REJECT] event=" not in dynamic_observer
for token in (
    "s_r100_blockmove_dynamic_reject_counts",
    "s_r100_blockmove_dynamic_reject_first",
    "ns_r100_blockmove_dynamic_observed_histogram(r->lr)",
    "s_r100_blockmove_dynamic_rejected_return.valid = true",
    "s_r100_blockmove_dynamic_rejected_returns++",
):
    require(CPU, token)

mapped_start = CPU.index("static bool ns_r100_blockmove_dynamic_lr_mapped")
mapped_end = CPU.index("static void ns_r100_blockmove_dynamic_histogram", mapped_start)
mapped_lr = CPU[mapped_start:mapped_end]
for token in (
    "!lr || (lr & 3u)",
    "lr >= RAMBase",
    "(uint64)lr + 4u <= (uint64)RAMBase + RAMSize",
    "lr >= 0x50000000u && lr < 0x50500000u",
    "ns_m18_guest_host_addr(lr) != 0u",
):
    require(mapped_lr, token)

# The retained-call census is part of the existing BlockMove observer, not a
# second independently armed instrument. Its tri-state masks keep unavailable
# TraceDB truth distinct from a measured predicate failure.
assert 'getenv("NS_M18_R100_BLOCKMOVE_CENSUS")' not in CPU
for token in (
    "NS_R100_BM_CENSUS_ACTION        = 1u << 0",
    "NS_R100_BM_CENSUS_ORDER         = 1u << 1",
    "NS_R100_BM_CENSUS_GENERATION    = 1u << 2",
    "NS_R100_BM_CENSUS_CHILD         = 1u << 3",
    "NS_R100_BM_CENSUS_WHOLE_ROW     = 1u << 4",
    "NS_R100_BM_CENSUS_CELL          = 1u << 5",
    "NS_R100_BM_CENSUS_ARITHMETIC    = 1u << 6",
    "NS_R100_BM_CENSUS_INTERVAL      = 1u << 7",
    "NS_R100_BM_CENSUS_TOTAL_OVERLAP = 1u << 8",
    "NS_R100_BM_CENSUS_EXACT_WRITER  = 1u << 9",
    "NS_R100_BM_CENSUS_NO_LATER      = 1u << 10",
    "NS_R100_BM_CENSUS_AMBIGUITY     = 1u << 11",
    "action:001,order:002,generation:004,child:008,whole-row:010,cell:020,",
    "arithmetic:040,interval:080,total-overlap:100,exact-writer:200,",
    "no-later:400,ambiguity:800",
    "uint32 pass_mask, reject_mask, unknown_mask, na_mask",
    "out.pass_mask |= NS_R100_BM_CENSUS_INTERVAL",
    "out.unknown_mask |= NS_R100_BM_CENSUS_INTERVAL",
    "out.na_mask |= traced | NS_R100_BM_CENSUS_AMBIGUITY",
):
    require(CPU, token)

census_start = CPU.index("static ns_r100_blockmove_census ns_r100_blockmove_call_census")
census_end = CPU.index("static bool ns_r100_blockmove_call_proves", census_start)
census_body = CPU[census_start:census_end]

# Half-open, 64-bit ranges prevent wrap from manufacturing an intersection or
# whole-row containment. The selected cell remains independently contained.
for token in (
    "const uint64 candidate_end = (uint64)candidate.source + candidate.words * 4u",
    "const uint64 call_end = (uint64)call.destination + call.bytes",
    "(uint64)call.destination < candidate_end",
    "call_end > candidate.source",
    "candidate.source >= call.destination && candidate_end <= call_end",
    "join.source_address >= call.destination",
    "(uint64)join.source_address + 4u <= call_end",
):
    require(census_body, token)

# Every detail row identifies an immutable completed invocation and its exact
# TraceDB interval; summary-time code must not reconstruct these from guest RAM.
for token in (
    "out.call_seq = call.seq",
    "out.token = call.token",
    "out.action_id = call.action_id",
    "out.trace_begin = call.trace_begin",
    "out.trace_end = call.trace_end",
    "out.trace_generation = call.trace_generation",
    "out.source = call.source",
    "out.destination = call.destination",
    "out.bytes = call.bytes",
):
    require(census_body, token)
assert "vm_read_memory" not in census_body

# A proving retained call has one total overlapping store, exactly one of the
# four immutable ROM writer PCs at the same sequence, and no later overwrite.
for token in (
    "NS_R100_BLOCKMOVE_WRITER0, NS_R100_BLOCKMOVE_WRITER1",
    "NS_R100_BLOCKMOVE_WRITER2, NS_R100_BLOCKMOVE_WRITER3",
    "out.overlap_matches == 1u",
    "out.exact_matches == 1u && out.exact_sequence == out.overlap_sequence",
    "out.later_matches == 0u",
    "call.trace_begin, call.trace_end, join.source_address, 4u",
    "call.trace_end, candidate.trace_begin, join.source_address, 4u",
):
    require(census_body, token)

summary_start = CPU.index("static void ns_r100_blockmove_summary")
summary_end = CPU.index("static void ns_r100_alias_summary", summary_start)
census_summary = CPU[summary_start:summary_end]
for token in (
    "census[intersecting - 1u] = evaluated",
    "base_provers == 1u && census_health",
    "base_provers > 1u",
    'call_result = "OWNED"',
    'call_result = "EXCLUDED"',
    'const char *call_result = "UNKNOWN"',
    'row_result = "OWNED"',
    'row_result = "EXCLUDED"',
    'const char *row_result = "UNKNOWN"',
    'wrapper_result = "OWNED"',
    'wrapper_result = "EXCLUDED"',
    'const char *wrapper_result = "UNKNOWN"',
    "[R100-BLOCKMOVE-CENSUS] join=",
    "[R100-BLOCKMOVE-CENSUS-ROW] join=",
    "[R100-BLOCKMOVE-CENSUS] SUMMARY rows=",
    "pass=%03x reject=%03x unknown=%03x na=%03x",
    "call=%llu token=%llu",
    "src=%08x dst=%08x len=%u trace=%llu..%llu",
):
    require(census_summary, token)

# Return registers are volatile under the ROM ABI. Empty-stack replay identity
# therefore comes only from the completed invocation and observer chronology.
empty_return = observer.index("if (!s_r100_blockmove_depth)")
pending_return = observer.index("ns_r100_blockmove_pending pending", empty_return)
return_replay_source = observer[empty_return:pending_return]
for forbidden in (
    "last_call.source == r->gpr[3]",
    "last_call.destination == r->gpr[4]",
    "last_call.bytes == r->gpr[5]",
):
    assert forbidden not in return_replay_source

# The entry must reject a forward-copy overlap where destination starts inside
# the source span, and the late proof must contain the entire captured row.
assert re.search(
    r"destination\s*<=\s*source\s*\|\|\s*\(uint64\)destination\s*>=\s*source_end",
    CPU,
)
assert re.search(r"candidate\.source.*call\.destination", CPU)
assert re.search(r"candidate\.source.*candidate\.words.*call\.destination.*call\.bytes", CPU, re.S)

# Expected values come from immutable candidate/call snapshots; the proving
# helper must not read guest RAM at late-summary time.
proof_start = CPU.index("static bool ns_r100_blockmove_call_proves")
proof_end = CPU.index("static void ns_r100_blockmove_summary", proof_start)
assert "vm_read_memory" not in CPU[proof_start:proof_end]

# The dynamic late join discovers the writer PC from the unique TraceDB overlap
# instead of assuming the fixed wrapper's four internal PCs. It then exact-
# matches that PC/value/size, proves strict ordering, and excludes later writes.
dynamic_census_start = CPU.index(
    "static ns_r100_blockmove_dynamic_census ns_r100_blockmove_dynamic_call_census"
)
dynamic_census_end = CPU.index(
    "static void ns_r100_blockmove_dynamic_join_summary", dynamic_census_start
)
dynamic_census = CPU[dynamic_census_start:dynamic_census_end]
for token in (
    "const uint64 row_end = (uint64)candidate.source + candidate.words * 4u",
    "const uint64 call_end = (uint64)call.destination + call.bytes",
    "candidate.source >= call.destination && row_end <= call_end",
    "join.source_address >= call.destination",
    "(uint64)join.source_address + 4u <= call_end",
    "ppc_jit_tracedb_range_count(",
    "call.trace_begin, call.trace_end, join.source_address, 4u",
    "out.overlap_matches == 1u",
    "out.target_pc, join.source_address, join.source_value, 4u",
    "out.exact_matches == 1u",
    "out.exact_sequence == out.overlap_sequence",
    "out.overlap_value == join.source_value",
    "out.exact_sequence < join.trace_first",
    "call.trace_end, candidate.trace_begin, join.source_address, 4u",
    "out.later_matches == 0u",
    "out.base_proof = out.reject_mask == 0u && out.unknown_mask == 0u",
):
    require(dynamic_census, token)
assert "NS_R100_BLOCKMOVE_WRITER0" not in dynamic_census
assert "vm_read_memory" not in dynamic_census

dynamic_summary_start = dynamic_census_end
dynamic_summary_end = CPU.index("static void ns_r100_alias_summary", dynamic_summary_start)
dynamic_summary = CPU[dynamic_summary_start:dynamic_summary_end]
for token in (
    "s_r100_blockmove_dynamic_rejected == 0u",
    "const uint32 substantive_mask = NS_R100_BMD_AMBIGUITY - 1u",
    "evaluated.reject_mask & substantive_mask",
    "evaluated.unknown_mask & substantive_mask",
    "base_provers == 1u",
    "c.pass_mask |= NS_R100_BMD_AMBIGUITY",
    "c.reject_mask |= NS_R100_BMD_AMBIGUITY",
    'call_result = "OWNED"',
    'call_result = "EXCLUDED"',
    'const char *call_result = "UNKNOWN"',
    'row_result = "OWNED"',
    'row_result = "EXCLUDED"',
    'const char *row_result = "UNKNOWN"',
    'const char *result = "UNKNOWN"',
    'result = "OWNED"',
    'result = "EXCLUDED"',
    "base_provers > 1u",
    "unknown_rows == 0u",
    "watch_mask == 0x0fu",
    "caller-owner=%s",
    "backchain=UNAVAILABLE",
    "[R100-BLOCKMOVE-DYNAMIC-CENSUS-ROW]",
    "[R100-BLOCKMOVE-DYNAMIC-CENSUS] SUMMARY",
):
    require(dynamic_summary, token)
assert "vm_read_memory" not in dynamic_summary

# Owner classification and the absent runtime backchain are explanatory only;
# neither may enter the per-call proof or aggregate health/verdict predicates.
for diagnostic_only in (
    "s_r100_handoff_owner_base",
    "s_r100_handoff_owner_hash",
    "caller_owner",
    "owner_offset",
    "backchain",
):
    assert diagnostic_only not in dynamic_census
require(CPU, "if (valid) ns_r100_blockmove_dynamic_join_summary(state)")


def dynamic_row(*, health=True, allocated=True, provers=1, unknown_calls=0):
    if provers == 1:
        return "OWNED"
    if provers > 1:
        return "UNKNOWN"
    if health and allocated and not unknown_calls:
        return "EXCLUDED"
    return "UNKNOWN"


# Measured action-6 arm: each of the four 0x0f rows had exactly one substantive
# prover plus one provisional ambiguity-unknown. Ambiguity is assigned only
# after prover counting, so those four rows are OWNED even though negative
# exclusion health was incomplete.
measured_four_rows = [
    dynamic_row(health=False, allocated=True, provers=1, unknown_calls=0)
    for _watch in range(4)
]
assert measured_four_rows == ["OWNED", "OWNED", "OWNED", "OWNED"]
assert dynamic_row(health=True, allocated=True, provers=0, unknown_calls=0) == "EXCLUDED"
assert dynamic_row(health=True, allocated=True, provers=2, unknown_calls=0) == "UNKNOWN"


assert dynamic_row() == "OWNED"
assert dynamic_row(provers=0) == "EXCLUDED"
assert dynamic_row(provers=2) == "UNKNOWN"
assert dynamic_row(unknown_calls=1) == "OWNED"
assert dynamic_row(health=False) == "OWNED"
assert dynamic_row(allocated=False) == "OWNED"
assert dynamic_row(provers=0, unknown_calls=1) == "UNKNOWN"
assert dynamic_row(provers=0, health=False) == "UNKNOWN"
assert dynamic_row(provers=0, allocated=False) == "UNKNOWN"

# TraceDB identity is an authentic reset epoch, not repaint generation/action.
for text, token in (
    (TRACE, "s_arena_generation"),
    (JIT, "generation"),
    (MAIN_H, "jit_store_generation"),
    (MAIN, "jit_store_generation"),
):
    require(text, token)


def replay(identity, first, current, capacity, overflow, overlaps):
    healthy = capacity and current < capacity and not overflow
    return identity and healthy and first <= current and overlaps == 0


assert replay(True, 1040226, 1040231, 0x800000, 0, 0)
assert not replay(True, 1040226, 1040231, 0x800000, 0, 1)


def return_replay(*, token, completed_token, sp, completed_sp, action,
                  completed_action, generation, completed_generation,
                  event, completed_event, healthy=True, overlaps=0):
    """Mirror the completed-call identity; return-time r3/r4/r5 are irrelevant."""
    return all((healthy, token == completed_token, sp == completed_sp,
                action == completed_action, generation == completed_generation,
                completed_event != 0, event == completed_event + 1,
                overlaps == 0))


completed = dict(token=91, completed_token=91, sp=0x106000,
                 completed_sp=0x106000, action=5, completed_action=5,
                 generation=3, completed_generation=3, event=1002,
                 completed_event=1001, overlaps=0)
assert return_replay(**completed)
assert not return_replay(**(completed | {"event": 1003}))
assert not return_replay(**(completed | {"token": 92}))
assert not return_replay(**(completed | {"sp": 0x106010}))
assert not return_replay(**(completed | {"action": 6}))
assert not return_replay(**(completed | {"generation": 4}))
assert not return_replay(**(completed | {"overlaps": 1}))

print("PASS: R100 BlockMove late join is bounded, generation-safe, and fail-closed")
