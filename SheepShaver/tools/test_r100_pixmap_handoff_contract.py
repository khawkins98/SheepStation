#!/usr/bin/env python3
"""Source contract for the identity-safe R100 source-handoff diagnostic."""

from pathlib import Path
import unittest


CPU = (Path(__file__).resolve().parents[1] /
       "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
START = CPU.index("/* NS_M18_R100_PIXMAP_HANDOFF=1")
END = CPU.index("/* NS_M18_R100_QD_COPY_CENSUS=1", START)
PROBE = CPU[START:END]
SINK_START = CPU.index("/* NS_M18_RAGE128PS_SELECTED_SINK=1")
SINK_END = CPU.index("static ns_rage128_qd_row", SINK_START)
SINK = CPU[SINK_START:SINK_END]


class R100PixmapHandoffContract(unittest.TestCase):
    def test_uses_section_relative_owner_offsets(self):
        for value in ("0x2293cu", "0x22a3cu", "0x22a50u", "0x23494u",
                      "0x0000c624u", "0x0000c62cu", "0x0000c630u",
                      "0x0000bd10u", "0x0000bd58u", "0x0000be68u",
                      "0x0000d394u", "0x0000d398u",
                      "0x0000d4b0u", "0x0000d4b4u",
                      "0x2c0ecu", "0x2d1b8u",
                      "0x2da40u", "0x39c68u"):
            self.assertIn(value, PROBE)
        self.assertNotIn("0x103d17ccu", PROBE)
        self.assertNotIn("0x103afaa4u", PROBE)

    def test_owner_requires_pef_shape_and_unique_path_signatures(self):
        self.assertIn("section_count != 0x00030002u", PROBE)
        self.assertIn("code_total != NS_R100_QD_OWNER_CODE_SIZE", PROBE)
        self.assertIn("ns_r100_handoff_validate_owner", PROBE)
        self.assertIn("0x91200cc8u, 0x7fc3f378u", PROBE)
        self.assertIn("base = pc - NS_R100_QD_OWNER_UPSTREAM_CALL", PROBE)
        for signature in ("0x901f0118u", "0x825b0118u", "0x816304acu",
                          "0x92b90000u"):
            self.assertIn(signature, PROBE)

    def test_requires_exact_supported_identity_and_live_controls(self):
        self.assertIn('strcmp(e.fragment_name, "ATY,Rage6ag")', PROBE)
        self.assertIn("e.length != 75105u", PROBE)
        self.assertIn("e.hash != 0x5ff478fcu", PROBE)
        self.assertIn("e.entry_hits", PROBE)
        self.assertIn("MachineAtiDisplayProbeEnabled()", PROBE)
        self.assertIn("MachineAtiAperturesEnabled()", PROBE)
        self.assertIn("MachineAtiRage128PsIdentityEnabled()", PROBE)
        self.assertIn("!MachineAtiR100IdentityEnabled()", PROBE)
        self.assertIn("status.active = status.probe && status.apertures", PROBE)
        self.assertIn("status.ps_env && status.r100_off", PROBE)
        self.assertIn("status.accepted = (status.rage6ag && status.live_qd) || status.active", PROBE)
        self.assertIn("s_r100_ndrv_qd_entry && s_r100_ndrv_qd_return", PROBE)
        for field in ("probe", "apertures", "ps_env", "r100_off", "live_qd",
                      "rage6ag", "active", "accepted"):
            self.assertIn(f"{field}=%u", PROBE)
        self.assertNotIn("identity_gate=%u", PROBE)
        self.assertNotIn("ndrv_gate=%u", PROBE)

    def test_pairs_entry_and_return_by_stack_pointer(self):
        self.assertIn("s_r100_handoff_inflight[i].sp == r->gpr[1]", PROBE)
        self.assertIn("out.output_pixmap = r->gpr[1] + 0x78u", PROBE)
        self.assertIn("out.input_pixmap = r->gpr[31] + 0x26u", PROBE)
        self.assertIn("ns_r100_snapshot_surface(out.output_pixmap)", PROBE)
        self.assertIn("s_r100_handoff_stray_returns", PROBE)
        self.assertIn("out.completed = true", PROBE)
        self.assertIn("call.input = ns_r100_snapshot_pixmap(call.object + 0x26u)", PROBE)
        self.assertIn("out.caller_lr = call.caller_lr", PROBE)
        self.assertIn("out.function_completed = true", PROBE)

    def test_validity_is_per_record_and_uses_exact_upstream_call_return(self):
        self.assertIn("r.completed && r.producer_joined", PROBE)
        self.assertIn("r.upstream_joined", PROBE)
        self.assertIn("r.upstream_completed", PROBE)
        self.assertIn("r.caller_offset == NS_R100_QD_OWNER_UPSTREAM_RETURN", PROBE)
        self.assertIn("valid_pairs", PROBE)
        self.assertIn("pair_valid=%u", PROBE)
        self.assertIn("call.object = r->gpr[30]", PROBE)
        self.assertIn("mid-JIT-block", PROBE)
        self.assertIn("call.input = ns_r100_snapshot_pixmap(call.object + 0x26u)", PROBE)
        self.assertIn("call.sp != r->gpr[1] + 0x650u", PROBE)
        self.assertIn("out.upstream_completed = true", PROBE)

    def test_pixmap_producer_is_joined_by_exact_destination(self):
        self.assertIn("NS_R100_PIXMAP_COPY_RING 256u", PROBE)
        self.assertIn("copy.dest = object + 0x26u", PROBE)
        self.assertIn("vm_read_memory_4(object)", PROBE)
        self.assertIn("copy.dest != call.object + 0x26u", PROBE)
        self.assertIn("copy.after = ns_r100_snapshot_pixmap(copy.dest)", PROBE)
        self.assertIn("copy.lr == pc && copy.sp == r->gpr[1]", PROBE)
        self.assertIn("pc == base + NS_R100_QD_OWNER_PIXMAP_COPY_ENTRY", PROBE)
        self.assertIn("r->lr == base + NS_R100_QD_OWNER_D394_RETURN", PROBE)
        self.assertIn("ns_r100_handoff_linked_branch", PROBE)
        self.assertIn("(instruction & 0xfc000003u) != 0x48000001u", PROBE)
        self.assertIn("NS_R100_QD_OWNER_D4B0_CALL", PROBE)
        self.assertIn("copy.return_call_valid = copy.d4b0_call", PROBE)
        self.assertIn("if (!copy.d394_call || !copy.completed", PROBE)
        self.assertNotIn("if (!copy.return_call_valid || !copy.completed", PROBE)
        self.assertNotIn("The PEF loader relocates +0xd394", PROBE)
        self.assertIn("only loader relocation stream targets its pidata", PROBE)
        self.assertIn("copy.entry_pc = pc", PROBE)
        self.assertIn("copy.d394_call = ns_r100_handoff_linked_branch", PROBE)
        self.assertIn("copy.object = object", PROBE)
        self.assertIn("copy.object != call.object", PROBE)
        self.assertIn("copy.pointer_rewritten", PROBE)
        self.assertIn("!copy.d394_call || !copy.completed", PROBE)
        self.assertIn("r.producer_joined && r.producer_completed", PROBE)
        self.assertIn("ns_r100_pixmap_descriptor_equal(copy.input, copy.after)", PROBE)
        self.assertIn("ns_r100_pixmap_descriptor_equal(copy.after, call.input)", PROBE)
        self.assertIn("copy.input.backing_hash == copy.after.backing_hash", PROBE)
        self.assertIn("copy.after.backing_hash == call.input.backing_hash", PROBE)
        self.assertIn("r.producer_object + 0x26u == r.input_pixmap", PROBE)
        self.assertIn("ns_r100_pixmap_descriptor_equal(r.upstream_input, r.input)", PROBE)
        self.assertIn("[R100-PIXMAP-PRODUCER]", PROBE)
        self.assertIn("return_off=%08x", PROBE)
        self.assertIn("return_valid=%u d394=%u d4b0=%u", PROBE)
        for predicate in ("candidates", "verified_return", "d394_return",
                          "completed", "object_equal", "dest_equal",
                          "source_seen", "pointer_rewritten",
                          "input_after_equal", "after_upstream_equal", "eligible"):
            self.assertIn(f"association.{predicate}", PROBE)

    def test_pixmap_comparison_covers_all_50_descriptor_bytes(self):
        self.assertIn("for (uint32 i = 0; i < 50u; i++)", PROBE)
        self.assertIn("s.descriptor_hash = descriptor_hash", PROBE)
        for field in ("base", "row_bytes", "top", "left", "bottom", "right",
                      "version", "pack_type", "pack_size", "h_res", "v_res",
                      "pixel_type", "pixel_size", "cmp_count", "cmp_size",
                      "plane_bytes", "table", "reserved"):
            self.assertIn(f"a.{field} == b.{field}", PROBE)

    def test_is_read_only_bounded_and_fail_closed(self):
        self.assertIn("NS_R100_HANDOFF_RING 2048u", PROBE)
        self.assertIn("NS_R100_HANDOFF_INFLIGHT 64u", PROBE)
        self.assertIn("[R100-PIXMAP] INVALID", PROBE)
        self.assertNotIn("vm_write_memory", PROBE)

    def test_ps_selected_sink_is_exact_bounded_and_read_only(self):
        self.assertIn('getenv("NS_M18_RAGE128PS_SELECTED_SINK")', SINK)
        self.assertIn("identity.active", SINK)
        self.assertIn("s_r100_handoff_owner_hash != 0x4be145fdu", SINK)
        for cell in ("0x8203a550u", "0x82043b78u", "0x8208b978u"):
            self.assertIn(cell, SINK)
        self.assertIn("NS_PS_SELECTED_SINK_RING = 4096u", SINK)
        self.assertNotIn("ns_r100_handoff_discover_owner(pc)", SINK)
        runtime = SINK[SINK.index("static inline void ns_m18_rage128ps_selected_sink"):]
        self.assertLess(runtime.index("pc != base + NS_R100_QD_OWNER_CONVERT_ENTRY"),
                        runtime.index("ns_r100_handoff_identity_gate()"))
        self.assertIn("pc != base + NS_R100_QD_OWNER_CONVERT_PRE_STORE", SINK)
        self.assertIn("r->gpr[29] != 0xffffffffu", SINK)
        runtime = SINK[SINK.index("static inline void ns_m18_rage128ps_selected_sink"):]
        self.assertIn("s_ps_selected_sink_dispatch_hints++", runtime)
        inline = SINK[SINK.index(
            'extern "C" void ppc_jit_aarch64_rage128ps_selected_sink_store'):]
        self.assertIn("pc != 0x103e6638u", inline)
        self.assertIn("record.r25 = address; record.r21 = value;", inline)
        self.assertIn("record.trace_begin = state.jit_store_next - 1u;", inline)
        self.assertIn("[RAGE128PS-SELECTED-SINK-INLINE]", SINK)
        self.assertNotIn("record.r25 = r->gpr[25]", runtime)
        self.assertNotIn("vm_write_memory", SINK)

    def test_ps_selected_sink_uses_immutable_manifest_writer_selection(self):
        self.assertIn("NSATIWatchCausalSnapshot(&manifest, &evidence)", SINK)
        self.assertIn("record.trace_sequence >= evidence.jit_trace_head", SINK)
        self.assertIn("record.trace_sequence + 1u, evidence.jit_trace_head", SINK)
        self.assertIn("later_matches == 0u", SINK)
        self.assertIn("record.r21 != manifest_raw[group]", SINK)
        self.assertIn("record.source_value != record.r21", SINK)
        self.assertIn("last_matches != 1u", SINK)
        self.assertIn("manifest_groups == 3u", SINK)
        self.assertNotIn("s_ps_selected_sink_total - 1u", SINK)
        self.assertIn("[RAGE128PS-SELECTED-SINK-GROUP]", SINK)
        self.assertIn("candidates=%u later_overlap=%u last_matches=%u selected=0", SINK)

    def test_ps_selected_sink_separates_sink_pixmap_and_producer_verdicts(self):
        self.assertIn("handoff.output_pixmap == selected->pixmap_address", SINK)
        self.assertIn("ns_r100_pixmap_full_equal", SINK)
        self.assertIn("handoff.producer_joined && handoff.producer_completed", SINK)
        self.assertIn("pixmap_matches == 1u", SINK)
        self.assertIn("selected_producers == 1u", SINK)
        self.assertIn("sink_valid=%u pixmap_valid=%u", SINK)
        self.assertIn("producer_valid=%u", SINK)
        self.assertIn("sink/PixMap provenance remains valid", SINK)

    def test_ps_selected_sink_census_accounts_before_selection(self):
        for bucket in ("SEQ", "CALL", "RETURN", "SOURCE", "MODE", "MANIFEST"):
            self.assertIn(f"NS_PS_SINK_REJECT_{bucket}", SINK)
        self.assertIn("admission_accounted == s_ps_selected_sink_total", SINK)
        self.assertIn("trace_queried == s_ps_selected_sink_total", SINK)
        self.assertIn("trace_exact == s_ps_selected_sink_total", SINK)
        self.assertIn("[RAGE128PS-SELECTED-SINK-REJECT]", SINK)
        self.assertIn("[RAGE128PS-SELECTED-SINK-CENSUS]", SINK)
        self.assertIn("reason=%s count=%u", SINK)

    def test_ps_selected_sink_association_probe_does_not_relax_object_match(self):
        self.assertIn("association_rows < 8u", SINK)
        self.assertIn("handoff.output_pixmap - record.pixmap_address", SINK)
        self.assertIn("association_descriptor += descriptor_equal", SINK)
        self.assertIn("association_backing += backing_equal", SINK)
        self.assertIn("[RAGE128PS-SELECTED-SINK-ASSOC]", SINK)
        self.assertIn("handoff.output_pixmap == record.pixmap_address &&", SINK)

    def test_ps_selected_sink_return_census_is_bounded_and_non_promoting(self):
        self.assertIn("NS_PS_SELECTED_SINK_OBSERVED = 16u", SINK)
        self.assertIn("NS_PS_SELECTED_SINK_PC_SAMPLES = 4u", SINK)
        self.assertIn("s_ps_selected_sink_observe_returns(pc, r->gpr[1], base)", SINK)
        self.assertIn("pc == call.caller_lr", SINK)
        # The observer sees every visited PC on behalf of every active call, so a
        # PC match alone attributes one token's continuation to all of them. Pin
        # the frame discriminator and the published rejects together: dropping
        # either would silently restore the broadcast, and a smaller target_seen
        # reads like better evidence rather than a withdrawn claim.
        self.assertIn("sp == call.entry_sp", SINK)
        self.assertIn("sp + 0xe0u == call.entry_sp", SINK)
        self.assertIn("call.target_sp_reject++", SINK)
        self.assertIn("call.known_return_sp_reject++", SINK)
        self.assertIn("target_sp_rejected=%u known_return_sp_rejected=%u", SINK)
        # The caller continuation is a return only if its preceding live
        # instruction is the exact linked call to this converter. LR+SP alone
        # can recur in an unrelated call site and must remain non-promoting.
        self.assertIn("call.caller_offset - 4u", SINK)
        self.assertIn("ns_r100_handoff_linked_branch", SINK)
        self.assertIn("NS_R100_QD_OWNER_CONVERT_ENTRY", SINK)
        self.assertIn("call.caller_instruction == 0x4e800421u", SINK)
        self.assertIn("ns_r100_ndrv_read32(call.caller_lr - 4u", SINK)
        self.assertIn("call.entry_ctr == base + NS_R100_QD_OWNER_CONVERT_ENTRY", SINK)
        self.assertIn("NS_R100_QD_OWNER_CONVERT_GLUE = 0x46d40u", PROBE)
        self.assertIn("ns_r100_handoff_convert_glue", SINK)
        for word in ("0x800c0000u", "0x90410014u", "0x7c0903a6u",
                     "0x804c0004u", "0x4e800420u"):
            self.assertIn(word, PROBE)
        self.assertIn("ns_r100_ndrv_read32(tvector, &entry)", PROBE)
        self.assertIn("entry == base + NS_R100_QD_OWNER_CONVERT_ENTRY", PROBE)
        self.assertIn("call.caller_call_valid = call.caller_direct || call.caller_indirect ||", SINK)
        self.assertIn("call.caller_glue", SINK)
        self.assertIn("if (call.caller_call_valid)", SINK)
        self.assertIn("call.returned = true", SINK)
        self.assertIn("call.return_pc = pc", SINK)
        self.assertIn("[RAGE128PS-SELECTED-SINK-CALLER]", SINK)
        self.assertIn("direct=%llu indirect=%llu glue=%llu reject=%llu", SINK)
        self.assertIn("caller_insn=%08x entry_ctr=%08x entry_r12=%08x tvector_entry=%08x", SINK)
        self.assertIn("caller_glue=%llu caller_reject=%llu", SINK)
        # An empty ring satisfies every conservation check, so an inert probe
        # prints the same healthy shape as a measured zero. Require the explicit
        # UNMEASURED line and the dependency that causes it.
        self.assertIn("[RAGE128PS-SELECTED-SINK-INERT]", SINK)
        self.assertIn("handoff_probe_required=NS_M18_R100_PIXMAP_HANDOFF", SINK)
        self.assertIn("!s_ps_selected_sink_call_total && !s_ps_selected_sink_total", SINK)
        self.assertIn("ns_ps_selected_sink_snapshot_call(call, true)", SINK)
        self.assertIn("prior.superseded = true", SINK)
        self.assertIn("return_accounted == unreturned", SINK)
        self.assertIn("return_observed == unreturned", SINK)
        # The observer keeps superseded calls for diagnostics, so its raw block
        # count can extend millions of blocks beyond the call's real window.
        # Pin entry/end chronology and partition every configured seam instead.
        self.assertIn("call.entry_dispatch = dispatch", SINK)
        self.assertIn("prior.window_end_dispatch = dispatch", SINK)
        self.assertIn("call.window_end_return_hits = s_ps_selected_sink_return_hits", SINK)
        self.assertIn("chronology_ok=%u seams_before=%llu seams_window=%llu seams_after=%llu", SINK)
        self.assertIn("record.call_window_end_return_hits -", SINK)
        self.assertIn("s_ps_selected_sink_return_hits -", SINK)
        self.assertIn("chronology_closed=%u chronology_valid=%u chronology_overlap=%u", SINK)
        self.assertIn("seams_before + seams_window + seams_after == s_ps_selected_sink_return_hits", SINK)
        self.assertIn("[RAGE128PS-SELECTED-SINK-RETURN]", SINK)
        self.assertIn("[RAGE128PS-SELECTED-SINK-RETURN-CENSUS]", SINK)
        observer = SINK[SINK.index("static void ns_ps_selected_sink_observe_returns"):]
        observer = observer[:observer.index("static void ns_ps_selected_sink_finalize_traces")]
        promote = observer.index("call.returned = true")
        self.assertLess(observer.index("sp == call.entry_sp"), promote)
        self.assertLess(observer.index("if (call.caller_call_valid)"), promote)
        self.assertIn("does not license a different PixMap field offset", SINK)

    def test_ps_selected_sink_records_required_call_and_pixmap_state(self):
        self.assertIn("record.source_address = r->gpr[17] >= 4u", SINK)
        self.assertIn("record.r30 = r->gpr[30]", SINK)
        self.assertIn("r->gpr[30] + 0x30u", SINK)
        self.assertIn("record.pixmap = ns_r100_snapshot_pixmap", SINK)
        for field in ("action_id", "mode_generation", "trace_begin", "call_token",
                      "sp", "lr", "return_pc"):
            self.assertIn(field, SINK)

    def test_ps_selected_sink_retains_pre_action_writers_for_manifest_selection(self):
        self.assertNotIn("NSATIRepaintLedgerState entry_state = {}", SINK)
        self.assertNotIn("record.action_id < evidence.close_chord_start_action", SINK)
        self.assertNotIn("record.action_id > evidence.close_chord_end_action", SINK)
        self.assertIn("record.trace_sequence >= evidence.jit_trace_head", SINK)
        self.assertIn("record.trace_sequence + 1u, evidence.jit_trace_head", SINK)
        self.assertIn("record.sp + 0xe0u == entry_sp", SINK)
        self.assertIn("candidate cache, not the evidence ring", SINK)
        self.assertIn("[RAGE128PS-SELECTED-SINK-RAW]", SINK)
        self.assertIn("causal=UNMEASURED", SINK)
        self.assertIn("manifest_shape_valid", SINK)


if __name__ == "__main__":
    unittest.main()
