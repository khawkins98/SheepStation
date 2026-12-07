#!/usr/bin/env python3
from pathlib import Path

src = (Path(__file__).parents[1] / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
receipt = (Path(__file__).parents[1] / "src/kpx_cpu/src/cpu/ppc/boot3_transaction_receipt.h").read_text()
assert 'getenv("NS_M18_BOOT3_TRANSACTION")' in src
assert src.count("ns_m18_boot3_transaction_check(regs_ptr()") == 4
assert "ns_dr_r24_live(bpc)" in src
assert "r->gpr[27] !=" in src and "ns_c5_fetch_be16(ns_m18_natmem_emu_base, r24)" in src
assert "0x84a279ecu" in src and "0x912c6d0cu" in src
assert "post-trap-continuation-bootstrap" not in src
assert "r24 == 0x5000dfa2u" in src
assert "bpc >= 0x68060000u && bpc < 0x68070000u" in src
assert "if (!dispatcher) {" in src
assert "NsBoot3AlineFrame(dsp, &caller_sp, &fault_slot)" in src
assert "caller_sp + 6u" in src
for trap in ("0xa81fu", "0xa025u", "0xa02eu", "0xa9a0u", "0xa014u", "0xa004u"):
    assert trap in src, trap
assert "dispatcher-A025-owned-consumption" in src
assert "dispatcher-A02E-relocation" in src
assert "r->gpr[8] == 0xd60eu" in src
assert "boot3_pre_reloc_sp - 0xd60eu" in src
assert "r->gpr[17] == caller_sp" in src
assert "dispatcher-A9A0-ptch-420" in src
assert "relocated_origin + 0x222eu" in src
assert "ns_boot3_tx_ram(caller_sp, 14u)" in src
assert "caller_sp + 10u" in src and "relocated_origin + 0x1fc0u" in src
assert "dispatcher-A014-owned-PB" in src
assert "tail_origin + 0x90cu" in src
assert "r->gpr[16] == s_boot3_tx_c8_pb" in src
assert "writer_pc=INCONCLUSIVE" in src
assert "s_boot3_tx_trap_hist[4096]" in src
assert "s_boot3_tx_events[32]" in src and "s_boot3_tx_a81f_candidates[8]" in src
assert "coverage=%s" in src and '"no-chain" : "chained"' in src
assert "predicate_pass=bounds:" in src
assert "caller_pc_candidate=%s%08x" in src
assert '"SUSPECTED:" : "UNAVAILABLE:"' in src
assert "for (unsigned rank = 0; rank < 16; ++rank)" in src
assert "NsBoot3A81fMask(bounds, request_sig, return_sig" in src
assert "const bool exact_boot2 = NsBoot3A81fExact(mask)" in src
assert "candidate-BOOT3-COMPLETE-adopted" in src
assert "preexec-B+E0-A025-request" in src
assert "preexec-B+E2-A025-complete" in src
assert "0x2b40u,0x003eu,0x41fau,0x0012u" in src
assert "r->gpr[8] != NS_BOOT3_V0228_RESOURCE_LENGTH" in src
assert "preexec-B+F6-A02E-copy-request" in src
assert "preexec-B+F8-A02E-copy-complete-structural" in src
assert "NS_BOOT3_V0228_RESOURCE_LENGTH" in src
assert "NS_BOOT3_V0228_COPY_LENGTH" in src
bridge = src[src.index("static bool ns_boot3_candidate_preexec_bridge"):src.index("static bool ns_boot3_relocated_tail_preexec")]
assert "ns_boot3_tx_hash" not in bridge
assert "copied_entry" in bridge
assert "dispatcher-A81F-request" not in src
assert "0x9ef831ceu" in src and "base, 1024u" in src
assert "s_candidate_loader_entry_signature" in src
assert "ns_candidate_loader_identity(base)" in src
assert "entry_liveness_seen(base, (uint32_t)r->gpr[1]" in src
assert "(uint32_t)r->gpr[15], bpc" in src
assert "s_candidate_loader.ambiguous();" not in src[src.index("if (!dispatcher) {"):src.index("/* The ROM A-line dispatcher")]
assert "NS_CSL_ENTRY" not in src
assert "NS_CSL_INITRES_REQUEST" in src and "offset == 0x166u" in src
assert "trap == 0xa995u && fault_pc >= 0x164u" in src
assert "fault_pc - 0x164u" in src
assert "s_candidate_loader.root_initres(base, pc, a7)" in src
assert "ns_c5_fetch_be16(ns_m18_natmem_emu_base, pc) != 0xa9a0u" in src
for seam in ("offset == 2u", "offset == 4u", "offset == 0x164u",
             "offset == 0x166u", "offset == 0x176u", "offset == 0x178u",
             "offset == 0x5f0u", "offset == 0x5f2u", "offset == 0x5feu",
             "offset == 0x600u"):
    assert seam in src, seam
assert "NsCandidateResultA7Owns(s_candidate_loader.boot2_request_slot, a7)" in src
assert "NsCandidateResultA7Owns(s_candidate_loader.boot3_request_slot, a7)" in src
assert "ns_boot3_tx_be32(result_slot)" in src
assert "NS_CSL_RAW_RETURN_BOOT2, base, pc, a7, 1946u, 0x84a279ecu, &returned" in src
assert "NS_CSL_RAW_RETURN_BOOT3, base, pc, a7, 55048u, 0x912c6d0cu, &returned" in src
assert "NsCandidateRawReturnedChainExtentBounded(RAMBase, RAMSize" in src
assert "s_candidate_loader_raw_returns.record(row)" in src
assert "NsCandidateRawReturnedChainPass(row)" in src
assert "completed_return_record(returned)" in src
assert "completed_return_seen(returned)" in src
assert "raw_body_bytes_count" in src
assert "raw_return total=%llu records=%u" in src
assert "first_failure=%s" in src and "raw_body_first16=RAW:" in src
assert "continuation_dedup=%llu" in src
assert "seen.raw_handle_valid == row.raw_handle_valid" in receipt
assert "seen.base == row.base && seen.pc == row.pc" in receipt
assert "seen.observed_hash == row.observed_hash" in receipt
assert "NsCandidateRawReturnedChainSameContinuation" in receipt
assert "NS_CSL_RAW_RETURN_BOOT2, base, pc, a7, 0x3fe0u, 0x1e330573u" in src
assert "Rehashing 0x3fe0 bytes inside" in src
assert "pc != origin + 0x222eu" in src and "pc != origin + 0x2230u" in src
tail_observer = src[src.index("static bool ns_boot3_relocated_tail_preexec"):src.index("static bool ns_candidate_loader_preexec_check")]
assert "origin + 0x8f2u" not in tail_observer
assert "origin + 0x8f4u" not in tail_observer
assert "origin + 0x8fau" not in tail_observer
assert "tail_origin,0x8f2u" in tail_observer
assert "tail_origin,0x8f4u" in tail_observer
assert "tail_origin,0x8fau" in tail_observer
assert "tail_origin,0x90cu" in tail_observer
assert "c8_bootdrive_writer[] = {0x317cu,0xfffbu,0x0018u}" in src
assert "ns_boot3_tx_words(pc,c8_bootdrive_writer,3u)" in src
assert "s_boot3_tx.bridge_stage == NS_BOOT3_BRIDGE_A02E_COMPLETE &&" in src
assert "static bool ns_boot3_relocated_tail_preexec(powerpc_registers *r, uint32_t pc,\n\tuint32_t raw_r24)" in src
assert "ns_boot3_relocated_tail_preexec(r, pc, raw_r24)" in src
assert "ns_candidate_loader_preexec_check(r, bpc, pc, r24)" in src
assert "words[] = {0x204bu, 0xa029u, 0x2f0bu, 0xa992u, 0x2f0bu}" in src
assert "c8_getvol_post[] = {0x31e8u,0x0016u,0x0210u}" in src
assert src.count("trap == 0xa9a0u && s_boot3_tx.bridge_stage == NS_BOOT3_BRIDGE_IDLE") == 1
assert src.count("trap == 0xa014u && s_boot3_tx.bridge_stage == NS_BOOT3_BRIDGE_IDLE") == 1
assert src.count("trap == 0xa004u && s_boot3_tx.bridge_stage == NS_BOOT3_BRIDGE_IDLE") == 1
assert "preexec-reloc+C5-A9A0-request" in src
assert "preexec-reloc+C5-A9A0-complete" in src
assert "C5NonTargetFrame c5_nontarget_frames[8]" in src
assert "top.request_sp == a7 && top.result_slot == a7 + 6u" in src
assert "c5_nontarget_last_result_slot == a7" in src
assert "(uint64_t)return_pc >= copy_lo + 8u" in src
assert "(uint64_t)return_pc < copy_hi" in src
assert "selector != 420u || return_pc != origin + 0x1fc0u" in src
assert "c5_target_tail[] = {0x21c8u,0x0914u,0x6100u,0x0264u}" in src
assert "(uint32_t)((int64_t)(return_pc - 2u) + displacement) == origin + 0x2222u" in src
assert "target_payload_pc" in tail_observer
assert "pc == origin + 0x2240u" in tail_observer
assert "pc == s_boot3_tx.c5_body" in tail_observer
assert "s_boot3_tx.stage == NS_BOOT3_TX_C5_PTCH" in tail_observer
assert "pc == origin + 0x2242u" in tail_observer
assert "pc == origin + 0x2246u" in tail_observer
assert "pc == origin + 0x1fc0u" in tail_observer
assert "!target_payload_pc && !owned_tail_pc" in tail_observer
assert "c5_payload_call[]" in src and "0x48e7u,0x001eu,0x4e90u" in src
assert "c5_payload_return[] = {0x4cdfu,0x7800u,0x4e75u}" in src
assert "a0 == s_boot3_tx.c5_body" in src
assert "s_boot3_tx.c5_payload_candidate(a0)" in src
assert "s_boot3_tx.c5_owned_target_fetch(a7,pc)" in src
assert "A7 is recorded, not promoted" in src
assert "s_boot3_tx.c5_payload_return_sp == a7" in src
assert "s_boot3_tx.c5_payload_return(a7,d0)" in src
assert "s_boot3_tx.c5_helper_rts(a7)" in src
assert "return_pc != origin + 0x1fc0u" in src
assert "s_boot3_tx.c5_caller_continuation(a7,d0)" in src
assert "not a claim that Boot3" in src
for constant in ("0x856u", "0xd708u", "0xceb2u"):
    assert constant in receipt
assert "tail_direct_branch[]" in src and "0x2028u,0x0320u,0x6704u" in src
assert "tail_copy_request[]" in src and "0x41fau,0x0030u,0x61ffu" in src
assert "0x224fu,0xa02eu" in src
assert "tail_copy_post[]" in src and "0x21cfu,0x0908u" in src
assert "ns_c5_fetch_be16(ns_m18_natmem_emu_base,pc) != 0x4ed7u" in src
assert "preexec-tail+856-copied-entry-owned" in src
assert "s_boot3_tx.tail_copy_request(origin,d0,a0,a1,d0,RAMBase,RAMSize)" in src
assert "s_boot3_tx.tail_copy_complete(a7,a7)" in src
assert "s_boot3_tx.tail_ready()" in src
assert "stage != NS_BOOT3_TX_C5_CALLER_CONT || !tail_ready()" in receipt
assert "preexec-reloc+C8-GetVol-complete" in src
assert "preexec-reloc+C8-BootDrive-post" in src
assert "0x221fu,0x6712u" in src
assert "NsC5PtchHandleExtent(ns_m18_natmem_emu_base" in src
assert "NsCandidateA0A3OwnHandle(s_candidate_loader.boot2_handle, a0, a3" in src
assert "ns_candidate_loader_boot2_identity(s_candidate_loader.boot2_body)" in src
assert "begin_in_flight_request(NS_CSL_REQUEST_BOOT1_A9A0" in src
assert "begin_in_flight_request(NS_CSL_REQUEST_BOOT2_A025" in src
assert "begin_in_flight_request(NS_CSL_REQUEST_BOOT2_A998" in src
assert "begin_in_flight_request(NS_CSL_REQUEST_BOOT2_A81F" in src
assert "finish_in_flight_request(NS_CSL_REQUEST_BOOT1_A9A0)" in src
assert "finish_in_flight_request(NS_CSL_REQUEST_BOOT2_A025)" in src
assert "finish_in_flight_request(NS_CSL_REQUEST_BOOT2_A998)" in src
assert "finish_in_flight_request(NS_CSL_REQUEST_BOOT2_A81F)" in src
assert "NsCandidatePostWordA7Owns(" in src and "s_candidate_loader.a998_arg_slot, a7" in src
assert "NsCandidateSameSysMapHandle(" in src and "s_candidate_loader.init_sys_handle" in src
assert "NsCandidateRefnumOwned" not in src
assert "TopMapHndl=%08x->%08x SysMapHndl=%08x->%08x" in src
assert "A995-ABSENT-UNDER-NO-CHAIN-COVERAGE" not in src
assert "PREEXEC-REQUEST-AND-CONTINUATION" in src
assert "DISPATCHER-CORROBORATED" in src and "UNOBSERVED" in src
assert "dispatcher_a995_seen(base, fault_pc, caller_sp)" in src
assert "dispatcher_a81f_seen(relocated_base, fault_pc, caller_sp)" in src
assert "NsCandidateRelocatedCopyOwned(base" in src
assert "s_candidate_loader.boot2_copy_hash" in src
assert "entry liveness only; not retired execution" in src
assert "System map absence NOT claimed" in src
assert "NS_CSL_PREEXEC_LANDMARKS" in src and "ns_candidate_loader_preexec_check" in src
for landmark in ("0x17au", "0x17eu", "0x180u"):
    assert landmark in receipt, landmark
assert "ns_candidate_loader_preexec_identity(offset, pc - offset)" in src
assert "ns_candidate_loader_boot2_identity(base)" in src
assert "s_candidate_loader.preexec_seen(landmark, bpc, (uint32_t)r->gpr[1]" in src
for register in ("r->gpr[8]", "r->gpr[9]", "r->gpr[14]", "r->gpr[15]",
	         "r->gpr[16]", "r->gpr[20]"):
    assert register in src, register
assert "preexec_observed=%llu" in src and "last_offset=%s%03x" in src
assert "observed preexec transitions; not retired execution" in src
assert "preexec_count offset=%03x count=%llu" in src
assert "preexec seq=%llu offset=%03x" in src
preexec = src[src.index("static bool ns_candidate_loader_preexec_check"):src.index("static void ns_boot3_tx_log")]
for forbidden in ("ns_boot3_tx_be32", "ns_c5_fetch_be16", "ns_c5_observe_byte", "pb"):
    assert forbidden not in preexec, forbidden
assert "ns_boot3_transaction_vm_result" not in src
assert "s_boot3_tx_vm_pending" not in src
assert "s_boot3_tx_c8_pre_bootdrive" in src
assert "s_boot3_tx_c8_vref" in src and "s_boot3_tx_c8_post_bootdrive" in src
assert "c8_structural=%u c8_semantic_equal=%u" in src
assert "c8_changed=%u" in src
assert "c8_acceptance_transition=%u" in src
assert "(uint16_t)s_boot3_tx_c8_d0 == 0" in src
assert "acceptance_transition && !s_boot3_tx.failed_closed ? \"MEASURED\" : \"INCONCLUSIVE\"" in src
assert "AMBIGUOUS-second-exact-Boot2-request-fail-closed" in src
assert "ns_boot3_tx_be32(s_boot3_tx.trap_result_slot)" in src
assert "pb == a5 - 0x190u" in src
dispatcher = src[src.index("if (dispatcher) {"):src.index("// NS_M18_C5_PTCH=1")]
assert "const uint32_t dsp = (uint32_t)r->gpr[1]" in dispatcher
assert "r->gpr[23]" not in dispatcher
assert dispatcher.index("trap == 0xa014u") < dispatcher.index("trap == 0xa004u")
assert dispatcher.index("trap == 0xa004u") < dispatcher.index("s_boot3_tx_c8_getvol_seen = true")
candidate_dispatcher = dispatcher[dispatcher.index("Dispatcher callbacks corroborate"):
                                 dispatcher.index("if (trap == 0xa81fu) s_boot3_tx_a81f_seen")]
assert "root_initres" not in candidate_dispatcher
assert "s_candidate_loader.step" not in candidate_dispatcher
body = src[src.index("static inline void ns_m18_boot3_transaction_check"):src.index("// NS_M18_C5_PTCH=1")]
for forbidden in ("vm_write", "Execute68k", "execute_68k", "WriteMac", "PPCExecute"):
    assert forbidden not in body, forbidden
print("boot3 transaction source hooks: ok")
