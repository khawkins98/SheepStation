#!/usr/bin/env python3
"""Static fail-closed contract for the R100 QuickDraw conversion probe."""

from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
CPU = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
MAIN = (ROOT / "src/Unix/main_unix.cpp").read_text()
TRACE = (ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/arena_tracedb.h").read_text()


def require(text: str, needle: str) -> None:
    assert needle in text, needle


for needle in (
    "NS_M18_R100_CONVERSION_PROBE",
	"NS_M18_R100_COPY_ALIAS_PROBE",
    "NS_R100_QD_OWNER_CONVERT_ENTRY = 0x39874u",
    "NS_R100_QD_OWNER_CONVERT_PRE_STORE = 0x39c60u",
    "NS_R100_QD_OWNER_FB_STORE = 0x39c68u",
    "NS_R100_QD_OWNER_CONVERT_MASKED = 0x39c70u",
    "NS_R100_QD_OWNER_CONVERT_RETURN = 0x39c9cu",
    "NS_R100_QD_OWNER_CONVERT_RETURN_ALT = 0x39d0cu",
    "NS_R100_CONVERSION_RING = 0x20000u",
    "NS_R100_CONVERSION_APER1_LO = 0x84000000u",
    "NS_R100_CONVERSION_APER1_HI = 0x86000000u",
    "Retain authenticated action-window stores",
    "s_r100_handoff_owner_hash == 0x4be145fdu",
    "ppc_jit_tracedb_match(record.trace_begin",
    "record.trace_matches == 1u",
    "record.overlap_matches == 1u",
    "record.overlap_sequence == record.trace_sequence",
    "record.no_later_write",
    "s_r100_conversion_finalize_cursor",
    "require direct_covered later in the fail-closed summary",
    "NSATIWatchManifestSnapshot",
    "NSATIWatchEvidenceSnapshot",
    "NSATIWatchCausalSnapshot",
    'strcmp(manifest.of_name, "ATY,Rage6ag") == 0',
    "manifest.vendor_id == 0x1002u && manifest.device_id == 0x5144u",
    "manifest.adapter == NS_ATI_WATCH_ADAPTER_R100_QD_LOCAL",
    "manifest_rgb555 || manifest_xrgb8888",
    "entry.pixel_bytes == manifest_pixel_bytes",
    "entry.cell_lane == 0u",
    "entry.raw_guest_cell & 0x00ffffffu",
    "manifest.run_nonce == expected_nonce",
    "manifest.close_action == state.close_action_id",
    "manifest.mode_generation == state.mode_generation",
    "evidence.refresh_generation == manifest.refresh_generation",
    "record.generation_at_sink <= manifest.refresh_generation",
    "record.trace_sequence < evidence.jit_trace_head",
    "record.action_id < evidence.close_chord_start_action",
    "record.action_id > evidence.close_chord_end_action",
    "ppc_jit_tracedb_range_count(record.trace_sequence + 1u",
    "state.jit_store_generation == evidence.jit_trace_generation",
    "state.jit_store_next >= evidence.jit_trace_head",
    "entry.aligned_cell_addr == (entry.pixel_addr & ~3u)",
    "group_points[group] |= 1u << i",
    "record.destination != group_address[group]",
    "record.output != group_raw[group]",
    "matches == 1u",
    "no conversion-source claim is licensed",
	"NS_R100_ALIAS_SCRATCH_LO = 0x107f0000u",
	"NS_R100_ALIAS_CANDIDATES = 8192u",
	"deterministic cleanup/open/close arm then executes 6,862 eligible copies",
	"a completed copy may still await",
	"const int32 words = (int16)raw4ac",
	"const uint32 raw4ac_word = vm_read_memory_4(context + 0x4acu)",
	"const uint32 raw4ac = raw4ac_word & 0xffffu",
	"raw4ac_word=%08x raw16=%04x extsh=%d",
	"(uint64)destination + bytes <= source || (uint64)source + bytes <= destination",
	"r->ctr != c->words - i",
	"join.ordered && ppc_jit_tracedb_range_count(",
	"conversion.alias_candidate_seq = candidate->seq",
	"ns_r100_alias_materialize(conversion)",
	"join.point_mask = conversion.point_mask",
	"candidate.destination == candidate.stream",
	"candidate.context_epoch == join.context_epoch",
	"no caller-row provenance is licensed",
	"NS_R100_ALIAS_REJECT_SIGNED_COUNT",
	'"signed-count", "32bit-wrap", "overlap", "ram-range", "scratch-range"',
	"const bool count_ok = words > 0 && words <= (int32)NS_R100_ALIAS_MAX_WORDS",
	"const bool overlap_ok = wrap_ok",
	"const bool ram_ok = count_ok",
	"const bool scratch_ok = count_ok",
	"const bool tracedb_ok = ledger.jit_store_capacity",
	"if (failure_mask)",
	"s_r100_alias_rejected++; return;",
	"[R100-COPY-ALIAS-REJECT] reason=%s",
	"NS_R100_ALIAS_LOSS_CONTEXT_TABLE",
	'"loop-range", "loop-source",',
	'"loop-ctr", "loop-duplicate"',
	"ns_r100_alias_loss(NS_R100_ALIAS_LOSS_LOOP_RANGE",
	"ns_r100_alias_loss(NS_R100_ALIAS_LOSS_LOOP_SOURCE",
	"ns_r100_alias_loss(NS_R100_ALIAS_LOSS_LOOP_CTR",
	"ns_r100_alias_loss(NS_R100_ALIAS_LOSS_LOOP_DUPLICATE",
	"same path still increments",
	"lost exactly once",
	"s_r100_alias_lost == 0u",
	"[R100-COPY-ALIAS-LOSS] reason=%s",
	"[R100-COPY-ALIAS-INCOMPLETE] count=%llu",
	"const uint64 entry_token = ++s_r100_alias_entry_token",
	"s_r100_alias_active_valid = false",
	"candidate.entry_token != s_r100_alias_active_token",
	"ns_r100_alias_backedge_mask",
	"return ns_r100_alias_full_mask(words) & ~1ull",
	"const uint64 first_pre = i ? candidate.iter_trace_head[i] :",
	"ppc_jit_tracedb_match(first_pre, conversion.trace_begin",
	"ppc_jit_tracedb_range_count(first_pre, conversion.trace_begin",
	"exact_matches == 1u && overlap_matches == 1u",
	"exact_store == last_overlap",
	"exact_store > previous_commit",
	"join.first_commit = singleton",
	"join.backedge = candidate.iter_mask",
	"join.ordered = ordered",
	"join.trace_end, conversion.trace_begin",
	"uint64 iter_trace_head[NS_R100_ALIAS_MAX_WORDS]",
	"ppc_jit_tracedb_range_count(c->iter_trace_head[i], ledger.jit_store_next",
	"overlap_writes == 0u",
	"c->iter_value[i] == value && c->iter_ctr[i] == r->ctr",
	"c->iter_r0[i] == r->gpr[0] && c->iter_r11[i] == r->gpr[11]",
	"ledger.jit_store_overflow == 0u",
	"NS_R100_ALIAS_DUPLICATE_EXEMPLARS = 8u",
	'e.resume ? "loop-resume" : "loop-duplicate"',
	"[R100-COPY-ALIAS-SOURCE]",
	"j.backedge && j.ordered && j.no_later_write",
):
	require(CPU, needle)

# Measured action-5 regression: candidate 1547 lane 13 repeated with identical
# operands while five unrelated interrupt stores advanced the global head. It
# is resumable only when none overlaps this lane's destination word.
def resume(identity, first_head, current_head, capacity, overflow, overlaps):
	healthy = capacity > 0 and current_head < capacity and overflow == 0
	return identity and healthy and first_head <= current_head and overlaps == 0

assert resume(True, 1040226, 1040231, 8388608, 0, 0)
assert not resume(True, 1040226, 1040231, 8388608, 0, 1)
assert not resume(True, 1040232, 1040231, 8388608, 0, 0)
assert not resume(True, 1040226, 1040231, 8388608, 1, 0)


def causal(*, action, live_refresh, trace_sequence, chord=(3, 4),
           manifest_refresh=627, target_head=6000, later_overlaps=0):
    """Mirror the immutable scan-pre boundary used to select a cell writer."""
    return (chord[0] <= action <= chord[1] and
            live_refresh <= manifest_refresh and
            trace_sequence < target_head and later_overlaps == 0)


# Measured arm: action 3 wrote all four cells before scan-pre. The superficially
# matching action-4 writes at live refresh 634 happened after frame 627.
assert causal(action=3, live_refresh=0, trace_sequence=5329)
assert not causal(action=4, live_refresh=634, trace_sequence=7735)
assert not causal(action=3, live_refresh=0, trace_sequence=5329,
                  later_overlaps=1)

require(MAIN, "state->refresh_generation = ati_pixel_ledger_refresh_generation")
require(MAIN, "state->mode_generation = ati_pixel_ledger_mode_generation")
require(MAIN, "row.masks[stage] == 0x0fu")
require(TRACE, "record[0] != pc || record[1] != address")
require(TRACE, "record[2] != value || record[4] != size")
require(TRACE, "ppc_jit_tracedb_range_count")


def lwz_extsh(word: int) -> int:
    """Mirror lwz(ctx+4ac) followed by extsh of the low half."""
    raw16 = word & 0xFFFF
    return raw16 - 0x10000 if raw16 & 0x8000 else raw16


assert lwz_extsh(0x00000020) == 32
assert lwz_extsh(0xABCD0020) == 32, "misleading BE high half must not become count"
assert lwz_extsh(0x0000FFE0) == -32, "low half must be sign-extended"


def verdict(*, owner=True, coverage=True, manifest=True,
            entry=1, pre=1, returned=1, close_action=1,
            groups=4, valid_records=4, ambiguous=0, watch_mask=0x0F,
            exact_mask=0x0F, action_lost=0, overflow=0,
            pre_action_lost=0):
    """Mirror the close-window conjunction; pre-window loss is report-only."""
    del pre_action_lost
    return all((owner, coverage, manifest, entry, pre, returned,
                close_action, groups, valid_records == groups, ambiguous == 0,
                watch_mask == 0x0F, exact_mask == 0x0F, action_lost == 0,
                overflow == 0))


assert verdict(pre_action_lost=4), "pre-window saturation must not poison complete close evidence"
assert not verdict(action_lost=1), "an action-window loss must fail closed"
assert not verdict(pre_action_lost=4, groups=0, valid_records=0,
                   watch_mask=0, exact_mask=0), "pre-window loss cannot license missing close rows"
require(CPU, "s_r100_conversion_pre_action_lost")
require(CPU, "state.action_id == 0u")
require(CPU, "s_r100_conversion_lost == 0u")

print("PASS: R100 conversion probe is APER1-retained, manifest-selected, and fail-closed")
