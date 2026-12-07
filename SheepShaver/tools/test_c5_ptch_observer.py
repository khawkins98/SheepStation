"""SOURCE-SHAPE (structural) guard: the bounded Boot3 C5 ptch observer.

A green result certifies only that this observer's seams, pinned v02.28
payload offsets, bounds and honesty strings are still present in
`ppc-cpu.cpp` / `vm_postinit_semantic_tail.h`. It does NOT certify that
the observer runs, that any offset is ever reached, that a receipt is ever
emitted, or that an emitted receipt is correct -- only an armed boot with
`NS_M18_C5_PTCH=1` can say that.

This suite is inside `test-all-offline`. It is kept there deliberately (it
catches a deleted seam cheaply and needs no build), but the tier prints it
under a STRUCTURAL heading so a green line is never read as behavioural.
See `ns_source_shape` and `docs/DIAGNOSTICS.md`, "Source-shape
(structural) tests".
"""

import unittest

from ns_source_shape import SourceShapeTestCase, load

SOURCE = load("src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp")
TAIL = load("src/Unix/vm_postinit_semantic_tail.h")


# ANCHOR NOTE (#1328), applies to the five tests marked "#1328" below.
# ------------------------------------------------------------------
# This module was BORN RED: it arrived on `main` in the 4919cd5ba squash
# already failing and has never passed there. The drift origin is a single
# branch-local commit, 5908b9b89 "Observe VM payload outcome symmetrically"
# (not an ancestor of `main`; findable only with `git log --all -S`), which
# restructured ~558 lines of ppc-cpu.cpp and updated three sibling tool tests
# -- test_post_makeready_join_source.py, test_vm_payload_return_receipt.py and
# the new test_vm_payload_outcome_source.py -- but did NOT touch this file.
# So the sixteen needles below were real once, on that branch, and the squash
# landed the post-restructure source next to the pre-restructure assertions.
#
# VERDICT, adjudicated seam by seam in #1328: every one is (a) -- the source
# expresses the same guarantee somewhere else. Nothing was weakened, and
# `ppc-cpu.cpp` is NOT touched by the repair. What 5908b9b89 actually did:
#
#   1. It moved the post-init semantic authentication OUT of the verbose
#      `ns_m18_c5_ptch_check` body into two dedicated owners,
#      `ns_c5_postinit_semantic_prefix_poll` / `..._tail_poll`, so that the
#      quiet and reduced C5 treatments observe the same authority instead of
#      letting a verbose checker mint success. Each moved predicate is intact
#      and several are now STRICTER (an opcode content check at +76cc, a live
#      `a2+0x4c == provider` service-identity check at +76ec, an `sp` overflow
#      bound, an explicit `raw_r24 == provider + 0x4c` on the frame path).
#   2. It deleted the three per-event `[VM-POSTINIT-SEMANTIC] ARMED /
#      PROVIDER-ENTRY / PROVIDER-FRAME` fprintf receipts in favour of one
#      `[VM-POSTINIT-SEMANTIC] summary` line. Those were receipts, not guards.
#      The assertions below now pin the surviving PREDICATES, which is the
#      guarantee the deleted strings only reported on.
#   3. It moved the payload-return / Gestalt('vm  ') pairing into the ordered
#      state machine in `src/Unix/vm_payload_outcome_state.h`, which is a
#      strictly stronger successor (five ordered stages, exact native midpoint
#      site PCs, 24 typed refusal reasons, payload content hash). That file is
#      owned by `test_vm_payload_return_receipt.py`, which already asserts
#      `e.r1 != entry_sp + 4u`, `e.opcode != 0xa1adu`, `e.d0 != 0x766d2020u`
#      and `e.stack_word == continuation` and is GREEN. This suite therefore
#      pins only the ppc-cpu.cpp half: the handoff that fills that evidence.
#
# STATED RESIDUAL, do not lose this (#1328): one conjunct of the old block,
# `s_c5_ptch_stack_return == s_c5_ptch_loader + 0x20u`, is not re-asserted
# anywhere. The successor requires `e.canonical_pc == continuation` and
# `e.stack_return == e.continuation`, i.e. self-consistency with the word
# saved at C5 entry, rather than equality with that literal. The anchor is
# IMPLIED -- `s_c5_ptch_entry_sp` is captured only after the `loader + 0x1e`
# `jsr (a0)` is re-authenticated (opcode 0x4e90, next 0x4cdf, handle extent
# and content hash re-verified), so the pushed word is loader+0x20 by 68k
# construction -- but it is not CHECKED. That is SUSPECTED-harmless, not
# verified harmless. The assertions below pin the implying chain instead, so
# deleting the implication still turns this module red.
class SourceShapeC5PtchObserverContract(SourceShapeTestCase):
    SHAPE_SOURCES = (SOURCE, TAIL)

    def test_postinit_tail_is_pure_and_treatment_symmetric(self):
        for forbidden in ("getenv", "fprintf", "printf", "vm_read", "vm_write",
                          "WriteMac", "spcflags", "VirtClock", "Pending"):
            self.assertNotIn(forbidden, TAIL)
        self.assertEqual(SOURCE.count(
            "s_c5_postinit_semantic_tail.poll("), 1)
        # #1328: the tail poll is no longer wired to the four dispatch seams
        # directly. 5908b9b89 put it behind the single owner
        # `ns_vm_payload_outcome_poll`, which calls the prefix and tail polls
        # in that order and is itself wired at the same four `regs_ptr()`
        # seams. Assert the wiring count on the owner AND the two calls inside
        # it, so dropping either the seam count or the delegation is a red.
        self.assertEqual(SOURCE.count("ns_vm_payload_outcome_poll(regs_ptr()"), 4)
        self.assertEqual(SOURCE.count(
            "ns_c5_postinit_semantic_tail_poll(r, bpc);"), 1)
        SOURCE.require_order(
            "static inline void ns_vm_payload_outcome_poll(powerpc_registers *r",
            "ns_c5_postinit_semantic_prefix_poll(r, bpc);",
            "ns_c5_postinit_semantic_tail_poll(r, bpc);",
            why="#1328: prefix arms the stage the tail then observes")
        self.assertNotIn("s_c5_postinit_semantic_state = 4", SOURCE)
        self.assertNotIn("s_c5_postinit_semantic_state = 5", SOURCE)
        self.assertNotIn("s_c5_postinit_semantic_state = 6", SOURCE)
        self.assertNotIn("s_c5_postinit_semantic_state = 7", SOURCE)

    def test_is_default_off_and_at_all_dispatch_seams(self):
        self.assertIn('getenv("NS_M18_C5_PTCH")', SOURCE)
        # Three JIT/cache seams plus the full and quiet uncached treatments.
        self.assertEqual(SOURCE.count("ns_m18_c5_ptch_check(regs_ptr(),"), 5)
        self.assertIn("c5_payload_observer", SOURCE)
        self.assertIn("s_c5_ptch_decode_cache_preexec", SOURCE)
        self.assertIn("s_c5_ptch_decode_cache_preexec_limit = 4096u", SOURCE)
        self.assertIn("DECODE-CACHE-RECEIPT-CAP", SOURCE)
        self.assertIn("continuation=UNOBSERVED-BEYOND-CAP", SOURCE)
        self.assertIn("s_c5_ptch_decode_cache_cap_reached", SOURCE)
        self.assertIn("s_c5_ptch_postinit_receipt_armed", SOURCE)
        self.assertIn("POSTINIT-RECEIPT-ARM", SOURCE)
        self.assertIn("POSTINIT-RECEIPT-CAP", SOURCE)
        self.assertIn("postinit-trajectory r24_offsets=", SOURCE)
        self.assertIn("s_c5_ptch_tail_offsets[32]", SOURCE)
        self.assertIn("s_c5_ptch_tail_repeats[32]", SOURCE)

    def test_uses_exact_v0228_c5_and_helper_content(self):
        self.assertIn("0x01a4u", SOURCE)
        self.assertIn("0x70746368u", SOURCE)
        self.assertIn("c5 + 0x20u", SOURCE)
        self.assertIn("c5 + 0x22u", SOURCE)
        self.assertIn("s_c5_ptch_id42", SOURCE)

    def test_vbl_tail_receipt_is_bounded_and_observational(self):
        for needle in (
                "VBL-SECTION", "off == 0x3b06u || off == 0x3b14u",
                "vm_read_memory_2(0x0160u)", "vm_read_memory_4(0x08eeu)",
                "s_c5_ptch_vbl_logs < 64u", "vbl_log_dropped",
                "VBL-WORKER-CALL", "s_c5_ptch_mp + 0x3ba2u",
                "s_c5_ptch_mp + 0x4fc2u", "s_c5_ptch_mp + 0x3ba6u",
                "s_c5_ptch_vbl_worker_logs++ < 32u", "VBL-UNLK target=",
                "s_c5_ptch_mp + 0x3b46u", "pc - 6u) == 0x4ceeu",
                "s_c5_ptch_vbl_cont_targets[8]", "VBL-TRACE offsets/opcodes=",
                "s_c5_ptch_vbl_trace_pc[64]", "current < 0x3af4u || current >= 0x3b4au"):
            self.assertIn(needle, SOURCE)

    def test_pairs_return_and_authenticates_extent_and_entry(self):
        self.assertIn("f.entry_sp + 6u", SOURCE)
        self.assertIn("NsC5PtchHandleExtent(", SOURCE)
        self.assertIn("NsC5PtchHandleExtentResultName", SOURCE)
        self.assertIn("pc == s_c5_ptch_loader + 0x1eu", SOURCE)
        self.assertIn("ns_c5_ptch_content_hash(mp, size) == s_c5_ptch_hash", SOURCE)
        self.assertIn("pc == s_c5_ptch_entry_pending", SOURCE)

    def test_is_read_only_and_bounded(self):
        self.assertIn("s_c5_ptch_frames[8]", SOURCE)
        self.assertIn("s_c5_ptch_offsets[256]", SOURCE)
        self.assertIn("s_c5_vm_frames[4]", SOURCE)
        body = SOURCE.split("static inline void ns_m18_c5_ptch_check", 1)[1]
        body = body.split("// ---------------------------------------------------------------------------", 1)[0]
        self.assertNotIn("vm_write_memory", body)

    def test_provider_loop_receipt_uses_live_service_identity(self):
        self.assertIn('getenv("NS_M18_VM_PROVIDER_LOOP_RECEIPT")', SOURCE)
        self.assertIn("ns_c5_ptch_be32(services + 0x4cu)", SOURCE)
        self.assertIn("s_c5_provider_range_receipt_hits", SOURCE)
        self.assertIn("[VM-PROVIDER-LOOP] RANGE", SOURCE)
        self.assertIn("[VM-PROVIDER-CALL] ARMED", SOURCE)
        self.assertIn("[VM-PROVIDER-CALL] ENTRY", SOURCE)
        self.assertIn("s_c5_provider_call_receipt_return = s_c5_ptch_mp + 0x76eeu", SOURCE)
        self.assertIn("s_c5_provider_call_receipt.arm", SOURCE)
        self.assertIn("(uint64_t)r24 < (uint64_t)provider + 0x600u", SOURCE)
        self.assertIn("r24 == provider + 0x4cu", SOURCE)
        self.assertIn("helper_words[]", SOURCE)
        self.assertIn("[VM-PROVIDER-LOOP] AUTH", SOURCE)
        self.assertIn("provider=%08x r24=%08x bpc=%08x", SOURCE)
        self.assertIn("[VM-PROVIDER-LOOP] REJECT", SOURCE)
        self.assertIn("s_c5_provider_loop_receipt_hits++ == 0", SOURCE)
        self.assertIn("PROVIDER-WIRE offset=%08x d0=%08x d5=%08x d6=%08x d7=%08x", SOURCE)

    def test_postinit_provider_result_receipt_is_bounded_and_semantic(self):
        # #1328: `[VM-POSTINIT-SEMANTIC] ARMED` and `... PROVIDER-ENTRY` were
        # per-event fprintf receipts deleted by 5908b9b89; one `summary` line
        # replaced them. Pin the arming PREDICATE those receipts reported on --
        # +76cc with the 0x3c00 opcode word present and d0 == 0 -- plus the
        # surviving summary string. The opcode read is NEW (the deleted form
        # took +76cc on the PC alone), so this is not a relaxation.
        self.assertIn("[VM-POSTINIT-SEMANTIC] summary", SOURCE)
        SOURCE.require_order(
            "pc == s_c5_ptch_mp + 0x76ccu",
            "ns_c5_fetch_be16(ns_m18_natmem_emu_base, pc) != 0x3c00u",
            "(uint32_t)r->gpr[8] != 0u",
            "s_c5_postinit_semantic_state = 1;",
            why="#1328: +76cc arming, content-checked before it arms")
        self.assertIn("s_c5_postinit_semantic_tail.stage == 7", SOURCE)
        self.assertIn("s_c5_postinit_semantic_tail.success ?", SOURCE)
        for offset, opcode in (("0x76ccu", "0x3c00u"), ("0x76ecu", "0x4e90u")):
            self.assertIn(offset, SOURCE)
            self.assertIn(opcode, SOURCE)
        for offset, opcode in (("0x76eeu", "0x3c00u"),
                               ("0x7702u", "0x4a46u"),
                               ("0x7704u", "0x670au")):
            self.assertIn(offset, TAIL)
            self.assertIn(opcode, TAIL)
        self.assertIn("offset == 0x7706u || offset == 0x7710u", TAIL)
        self.assertIn("(uint16_t)current_d6 != (uint16_t)d0", TAIL)
        self.assertIn("authenticated C5/provider receipt", SOURCE)

    def test_postinit_provider_entry_authenticates_hidden_jsr_transition(self):
        self.assertIn("one generated\n\t\t * block hides that dynamic 68k PC", SOURCE)
        self.assertIn("s_c5_postinit_semantic_arg = ns_c5_ptch_be32", SOURCE)
        # #1328: the JSR-transition authentication moved from
        # `ns_m18_c5_ptch_check` into `ns_c5_postinit_semantic_prefix_poll`,
        # which names `r->gpr[1]` once as a local `sp` instead of repeating the
        # cast. Same three conjuncts -- the four-byte stack contraction, the
        # bounded read, and the exact +76ee saved return -- plus a new
        # `sp <= 0xfffffffbu` overflow bound and a new live `a2+0x4c ==
        # provider` service-identity check. The two dropped needles
        # (`r24 - provider, (uint32_t)r->gpr[1]` and
        # `s_c5_postinit_semantic_arg, (uint32_t)r->gpr[8]`) were ARGUMENT
        # LISTS of the deleted PROVIDER-ENTRY fprintf, not guards; the range
        # guard and the argument capture they stood next to are pinned here.
        SOURCE.require_order(
            "const uint32_t sp = (uint32_t)r->gpr[1];",
            "ns_c5_ptch_be32(a2 + 0x4cu) != provider",
            "s_c5_postinit_semantic_arg = ns_c5_ptch_be32(sp);",
            "s_c5_postinit_semantic_state = 2;",
            why="#1328: +76ec stages the call only against the live provider")
        self.assertIn("pc >= provider && (uint64_t)pc < (uint64_t)provider + 0x600u",
                      SOURCE)
        self.assertIn("sp <= 0xfffffffbu && sp + 4u == s_c5_postinit_semantic_sp", SOURCE)
        self.assertIn("ns_c5_ptch_be32(sp) == s_c5_ptch_mp + 0x76eeu", SOURCE)
        self.assertIn("(uint32_t)r->gpr[14], (uint32_t)r->gpr[15]", SOURCE)

    def test_postinit_provider_frame_survives_hidden_entry(self):
        # #1328: the hidden-entry frame path also moved into
        # `ns_c5_postinit_semantic_prefix_poll`. The old form inferred "we are
        # at the provider's +4c loop" from its enclosing block; the successor
        # states it outright as `raw_r24 == provider + 0x4cu`, and reads the
        # saved return inline instead of via a `frame_return` local. The
        # dropped `provider, r24, frame_a6, (uint32_t)r->gpr[1]` needle was the
        # PROVIDER-FRAME fprintf's argument list. NOTE the two anchors below
        # that still pass ("provider prologue is authenticated above as LINK
        # a6,#0" and the bare `frame_a6` capture) live in the RETAINED
        # `[VM-PROVIDER-LOOP] AUTH` region of `ns_m18_c5_ptch_check`, not in
        # the owner -- this test spans both halves by design.
        self.assertIn("provider prologue is authenticated above as LINK a6,#0", SOURCE)
        self.assertIn("const uint32_t frame_a6 = (uint32_t)r->gpr[22]", SOURCE)
        SOURCE.require_order(
            "s_c5_postinit_semantic_state == 1 && raw_r24 == provider + 0x4cu",
            "frame_a6 <= 0xfffffff3u &&",
            "ns_c5_ptch_ram_extent(frame_a6 + 4u, 8u)",
            "ns_c5_ptch_be32(frame_a6 + 4u) == s_c5_ptch_mp + 0x76eeu",
            "s_c5_postinit_semantic_sp = frame_a6 + 8u;",
            "s_c5_postinit_semantic_arg = ns_c5_ptch_be32(frame_a6 + 8u);",
            "s_c5_postinit_semantic_tail.arm_provider_entry(",
            why="#1328: the +4c LINK frame authenticates the hidden entry")

    def test_postinit_provider_result_survives_hidden_return_block(self):
        self.assertIn("first durable post-call boundary (+7702) sees", SOURCE)
        self.assertIn("(stage == 3 || stage == 4) && offset == 0x7702u", TAIL)
        self.assertIn("opcode != 0x4a46u", TAIL)
        self.assertIn("provider_return_sp > 0xfffffffbu", TAIL)
        self.assertIn("sp != provider_return_sp + 4u", TAIL)
        self.assertIn("A hidden +76ee is admitted only", TAIL)
        self.assertIn("stage = 5", TAIL)
        self.assertIn("never directs guest", TAIL)

    def test_trajectory_return_and_semantic_result_are_exactly_paired(self):
        self.assertIn("r24 - s_c5_ptch_mp", SOURCE)
        # #1328: the payload-return pairing at `loader + 0x20` with the
        # contracted stack `entry_sp + 4u` moved wholesale into the ordered
        # state machine in `src/Unix/vm_payload_outcome_state.h` (5908b9b89),
        # which is a strictly stronger successor and is guarded by
        # `test_vm_payload_return_receipt.py` -- it asserts `e.r1 != entry_sp
        # + 4u`, `e.opcode != 0xa1adu`, `e.d0 != 0x766d2020u` and
        # `e.stack_word == continuation`, and is green. Do NOT duplicate those
        # here. What this suite still owns is the ppc-cpu.cpp half: the chain
        # that makes `continuation` mean `loader + 0x20` in the first place,
        # and the handoff that feeds it into the owner. See the STATED
        # RESIDUAL in the module ANCHOR NOTE -- the literal equality is now
        # implied by this chain rather than checked, so the chain is the guard.
        SOURCE.require_order(
            "pc == s_c5_ptch_loader + 0x1eu && opcode == 0x4e90u",
            "ns_c5_ptch_content_hash(mp, size) == s_c5_ptch_hash",
            "s_c5_ptch_entry_sp = (uint32_t)r->gpr[1];",
            "s_c5_ptch_stack_return = ns_c5_ptch_be32(s_c5_ptch_entry_sp);",
            "s_c5_ptch_loader + 0x20u);",
            why="#1328: entry_sp is captured only at the reauthenticated "
                "loader+0x1e JSR, which is what makes the saved word +0x20")
        self.assertIn("e.entry_sp = s_c5_ptch_entry_sp; e.continuation = "
                      "s_c5_ptch_stack_return;", SOURCE)
        self.assertIn("e.stack_return = ns_c5_ptch_be32(s_c5_ptch_entry_sp);", SOURCE)
        self.assertIn("s_c5_ptch_mp + 0x741eu", SOURCE)
        self.assertIn("ns_c5_ptch_be32(0x0b78u)", SOURCE)
        self.assertIn("pc == s_c5_ptch_mp + 0x741eu", SOURCE)
        self.assertIn("s_c5_ptch_store_a4 = (uint32_t)r->gpr[20]", SOURCE)
        self.assertIn("VMGLOBALS-STORE-POST", SOURCE)
        self.assertIn('published ? "VERIFIED" : "NO"', SOURCE)
        self.assertIn("B78-INTERMEDIATE", SOURCE)
        self.assertNotIn("VMGLOBALS-CANDIDATE", SOURCE)
        self.assertNotIn("vmglobals_rejected", SOURCE)
        self.assertIn("pc == s_c5_ptch_mp + 0x6b9cu", SOURCE)
        self.assertIn("opcode == 0xa030u", SOURCE)
        self.assertIn("pc == s_c5_ptch_mp + 0x6bccu", SOURCE)
        self.assertIn("opcode == 0xa074u", SOURCE)
        self.assertIn("s_c5_decision_frames[4]", SOURCE)
        self.assertIn("pc == s_c5_ptch_mp + 0x6c14u", SOURCE)
        self.assertIn("pc == s_c5_ptch_mp + 0x6c24u", SOURCE)
        self.assertIn("pc == s_c5_ptch_mp + 0x6c56u", SOURCE)
        self.assertIn("pc == s_c5_ptch_mp + 0x6dacu", SOURCE)
        self.assertIn("store_width=16 publication=NO", SOURCE)
        self.assertIn("MODIFIER-BRANCH-6BAC d0=%08x d1=%08x", SOURCE)
        self.assertIn("MODIFIER-BRANCH-6BBA d0=%08x d1=%08x", SOURCE)
        self.assertIn("bpc=%08x cr=%08x xer=%08x", SOURCE)
        self.assertIn("[C5-PTCH] PPC-STEP", SOURCE)
        self.assertIn("s_c5_ppc_steps < 64u", SOURCE)
        self.assertIn("cur_pc >= 0x68060c60u", SOURCE)
        self.assertIn("cur_pc >= 0x68062a60u", SOURCE)
        self.assertIn("cur_pc >= 0x68067f60u", SOURCE)
        self.assertIn("pc == s_c5_ptch_mp + 0x7a92u", SOURCE)
        self.assertIn("pc == s_c5_ptch_mp + 0x7502u", SOURCE)
        self.assertIn("pc == s_c5_ptch_mp + 0x7506u", SOURCE)
        self.assertIn("pc == s_c5_ptch_mp + 0x7508u", SOURCE)
        self.assertIn("pc == s_c5_ptch_mp + 0x750au", SOURCE)
        self.assertIn("[C5-PTCH] INIT-RETURN", SOURCE)
        self.assertIn("0x76b6u", SOURCE)
        self.assertIn("0x76ccu", SOURCE)
        self.assertIn("0x7782u", SOURCE)
        self.assertIn("[C5-PTCH] RANGE-INIT", SOURCE)
        self.assertIn("desc_flags=%04x desc_word14=%08x", SOURCE)
        self.assertNotIn("desc_last=", SOURCE)
        self.assertRegex(
            SOURCE.raw,
            r"ns_c5_ptch_ram_extent\(a4 \+ 0x14u, 4u\)\s*"
            r"\? ns_c5_ptch_be32\(a4 \+ 0x14u\)",
        )
        self.assertIn("0x1278u", SOURCE)
        self.assertIn("0x1284u", SOURCE)
        self.assertIn("0x12b0u", SOURCE)
        self.assertIn("0x12b6u", SOURCE)
        self.assertIn("[C5-PTCH] RANGE-LIST", SOURCE)
        self.assertIn("[C5-PTCH] RANGE-NODE", SOURCE)
        self.assertIn("i < 16u", SOURCE)
        self.assertIn("[C5-PTCH] CEILING-FLOW", SOURCE)
        self.assertIn("0x6d46u", SOURCE)
        self.assertIn("0x6d5cu", SOURCE)
        self.assertIn("0x73e6u", SOURCE)
        self.assertIn("0x7480u", SOURCE)
        self.assertIn("ns_c5_ptch_be32(0x0cf0u)", SOURCE)
        self.assertIn("[C5-PTCH] DESCRIPTOR-HEADER", SOURCE)
        self.assertIn("count <= 64u", SOURCE)
        self.assertIn("stride >= 12u", SOURCE)
        self.assertIn("type == 1u || type == 6u", SOURCE)
        self.assertIn("[C5-PTCH] DESCRIPTOR-SUM", SOURCE)
        # #1328: the in-file Gestalt('vm  ') pairing survives verbatim in
        # `ns_c5_vm_outcome_check`, rewritten as early-return refusals and a
        # named field store rather than an aggregate initialiser. 5908b9b89
        # also ADDED a sample cap, an r24/opcode dedup and a PC range bound
        # around it. The bounded-ring and overflow accounting are asserted
        # further down (`s_c5_vm_frames[4]`, `vm_overflow=%llu`).
        SOURCE.require_order(
            "opcode != 0xa1adu ||",
            "(uint32_t)r->gpr[8] != 0x766d2020u) return;",
            "++s_c5_vm_calls;",
            "s_c5_vm_frames[s_c5_vm_depth++].resume_pc = pc + 2u;",
            "else { ++s_c5_vm_overflow;",
            why="#1328: pair the real A1AD with its exact next-PC continuation")
        self.assertIn("if (s_c5_vm_depth && pc == "
                      "s_c5_vm_frames[s_c5_vm_depth - 1u].resume_pc)", SOURCE)
        for field in ("payload_returns=%llu", "decode_cache_preexec=%llu", "offset_dropped=%llu",
                      "vm_calls=%llu", "vm_returns=%llu", "vm_overflow=%llu"):
            self.assertIn(field, SOURCE)

    def test_leaf_scan_receipt_reads_bound_at_entry_and_labels_ambient_honestly(self):
        # The scan bound (a4+0x1c) is read at the reliably-firing authenticated
        # CALL entry, not at provider+0x4c (which DR chaining hides -> false 0).
        self.assertIn("[VM-LEAF-SCAN] BOUND", SOURCE)
        self.assertIn("ns_c5_ptch_be32(scan_a4 + 0x1cu)", SOURCE)
        self.assertIn("ns_c5_ptch_be32(scan_a4 + 0x24u)", SOURCE)
        self.assertIn("s_c5_provider_scan_bound_seen = true", SOURCE)
        self.assertIn("[VM-LEAF-SCAN] summary", SOURCE)
        # The RAM-scaled interpretation of `limit` must stay documented so a future
        # reader does not re-read the 0xfc00-vs-0x1f7c3 gap as a New-side defect.
        self.assertIn("RAM-scaled", SOURCE)
        # The 6806da60 counter (~limit+2) is AMBIGUOUS on same-RAM runs: it must be
        # banked neither as ambient nor as a scan-completion count until a PPC-visible
        # FE06 native-entry probe with the per-iteration page arg disambiguates it.
        self.assertIn("da60_visits", SOURCE)
        self.assertIn("AMBIGUOUS control, do NOT bank either reading", SOURCE)
        self.assertNotIn("da60_ambient", SOURCE)

    def test_fe06_dispatch_probe_counts_before_gate_with_ambient_control(self):
        # Counted before the dr_r24_live early-return so post-latch iterations count.
        self.assertIn("[VM-FE06-DISPATCH]", SOURCE)
        self.assertIn("s_c5_fe06_disp_cand[3]", SOURCE)
        self.assertIn("0x6806e8ccu", SOURCE)  # shared-DR ambient control candidate
        self.assertIn("AMBIENT-CONTROL", SOURCE)
        # r24 span pins the loop model (narrow = one internal loop site = model A).
        self.assertIn("r24_span", SOURCE)
        self.assertIn("model A", SOURCE)
        self.assertIn("model B", SOURCE)
        # The probe must sit above the gate (payload-active branch precedes the
        # `!ns_dr_r24_live(bpc)` return), else it only sees the first round-trip.
        probe = SOURCE.index("for (unsigned i = 0; i < 3; ++i) {")
        gate = SOURCE.index("(!ns_dr_r24_live(bpc) && !s_c5_fe06_native_active) &&")
        self.assertLess(probe, gate)

    def test_provider4c_raw_fe06_rows_are_bounded_and_accounted(self):
        self.assertIn("s_c5_provider4c_fe06_log_limit = 96u", SOURCE)
        self.assertIn(
            "s_c5_provider4c_fe06_logs < s_c5_provider4c_fe06_log_limit",
            SOURCE,
        )
        self.assertIn("s_c5_provider4c_fe06_dropped++", SOURCE)
        self.assertIn("provider4c_fe06_logs=%llu/%llu", SOURCE)
        self.assertIn("provider4c_fe06_dropped=%llu", SOURCE)

    def test_postscan_trajectory_requires_structural_provider_return(self):
        self.assertIn("[VM-POSTSCAN] ARMED-RETURN", SOURCE)
        self.assertIn("[VM-POSTSCAN] summary", SOURCE)
        self.assertIn("[VM-POSTSCAN] step", SOURCE)
        self.assertIn("s_c5_provider_call_receipt.accept_return(pc, (uint32_t)r->gpr[1])", SOURCE)
        self.assertNotIn("s_c5_postscan_prev_in && !cur_in", SOURCE)
        self.assertIn("s_c5_postscan_exit_is_patch", SOURCE)
        # Bounded ring; reaching the patch return range stops recording.
        self.assertIn("s_c5_postscan_n < 128u", SOURCE)
        self.assertIn("cur >= s_c5_ptch_mp + 0x76eeu", SOURCE)

    def test_nested_allocator_has_separate_stack_paired_receipt(self):
        self.assertIn("pc == provider + 0x16u", SOURCE)
        self.assertIn("opcode == 0x4ebau && next == 0xff52u", SOURCE)
        self.assertIn("provider + 0x1au", SOURCE)
        self.assertIn("provider - 0x96u", SOURCE)
        self.assertIn("[VM-PROVIDER-NESTED] ENTRY", SOURCE)
        self.assertIn("[VM-PROVIDER-NESTED] RETURN", SOURCE)

    def test_provider_fe06_helper_is_content_and_stack_authenticated(self):
        for word in ("0x226fu", "0x0004u", "0x206fu", "0x0008u",
                     "0x7000u", "0xfe06u", "0x4e75u"):
            self.assertIn(word, SOURCE)
        self.assertIn("pc == provider + 0x30u", SOURCE)
        self.assertIn("opcode == 0x4ebau && next == 0x03b2u", SOURCE)
        self.assertIn("provider + 0x3e4u", SOURCE)
        self.assertIn("provider + 0x34u", SOURCE)
        self.assertIn("ns_c5_ptch_be32(call_sp) == buffer", SOURCE)
        self.assertIn("ns_c5_ptch_be32(call_sp + 4u) == count", SOURCE)
        self.assertIn("[VM-PROVIDER-FE06] ENTRY", SOURCE)
        self.assertIn("[VM-PROVIDER-FE06] RETURN", SOURCE)
        self.assertIn("observed status; no outcome inference", SOURCE)
        self.assertIn("pc == provider + 0x42u", SOURCE)
        self.assertIn("OUTER-RETURN", SOURCE)
        self.assertIn("reach only; no provider-outcome inference", SOURCE)
        call_predicate = SOURCE.index("pc == provider + 0x30u")
        helper_auth = SOURCE.index("bool fe06_helper_ok =", call_predicate)
        self.assertLess(call_predicate, helper_auth)
        lifecycle = SOURCE.index("static inline void ns_fe06_symmetric_poll")
        lifecycle_end = SOURCE.index("static uint64_t s_c5_provider_status_boundary_hits",
                                     lifecycle)
        lifecycle_body = SOURCE[lifecycle:lifecycle_end]
        self.assertEqual(lifecycle_body.count(
            "s_c5_fe06_helper_receipt.accept_entry"), 1)
        self.assertEqual(lifecycle_body.count(
            "s_c5_fe06_helper_receipt.accept_return"), 1)
        self.assertIn("s_c5_fe06_helper_returned = true", SOURCE)
        status = SOURCE.index("pc == provider + 0x42u")
        self.assertLess(SOURCE.index("s_c5_fe06_helper_returned &&", helper_auth), status)
        self.assertIn("s_c5_fe06_helper_receipt.call_sp + 8u", SOURCE)
        self.assertIn("postcall_words[]", SOURCE)
        for word in ("0x3c00u", "0x504fu", "0x6f08u", "0x3c3cu",
                     "0xfd8bu", "0x6002u"):
            self.assertIn(word, SOURCE)
        self.assertIn("s_c5_fe06_helper_returned = false", SOURCE)

    def test_postinit_descriptor_lookup_is_invocation_owned(self):
        self.assertIn('c5_descriptor_lookup_receipt.h', SOURCE)
        self.assertIn("s_c5_postinit_semantic_tail.stage == 7", SOURCE)
        self.assertIn("s_c5_postinit_semantic_tail.success", SOURCE)
        self.assertIn("success = offset == 0x7710u", TAIL)
        self.assertIn("const bool lookup_identity_site = pc == s_c5_ptch_mp + 0x127eu", SOURCE)
        self.assertIn("pc == s_c5_ptch_mp + 0x1280u ||", SOURCE)
        self.assertIn("pc == s_c5_ptch_mp + 0x702eu || pc == lookup_entry ||", SOURCE)
        self.assertIn("const bool payload_identity_ok = lookup_identity_site && s_c5_ptch_size >= 0x7032u", SOURCE)
        self.assertIn("ns_c5_ptch_content_hash(s_c5_ptch_mp, s_c5_ptch_size) == s_c5_ptch_hash", SOURCE)
        for offset, word in (("0x1280u", "0xfb40u"),
                             ("0x0dc2u", "0x4ebau"),
                             ("0x702eu", "0x9d92u"),
                             ("0x7032u", "0x4ebau")):
            self.assertIn(offset, SOURCE)
            self.assertIn(word, SOURCE)
        self.assertIn("pc == s_c5_ptch_mp + 0x127eu", SOURCE)
        self.assertIn("const uint16_t range_producer_opcode = RAMBase == 0", SOURCE)
        self.assertIn("? 0x2f04u : M68K_EMUL_OP_FIX_MEMTOP", SOURCE)
        self.assertIn("opcode == range_producer_opcode && next == 0x4ebau", SOURCE)
        self.assertIn("s_c5_ptch_mp + 0x1282u + (int16_t)0xfb40u == lookup_entry", SOURCE)
        self.assertIn("a7 >= 4u && ns_c5_ptch_ram_extent(a7 - 4u, 4u)", SOURCE)
        self.assertIn("s_c5_descriptor_lookup_receipt.prepare(a7, a6, d4, d4", SOURCE)
        self.assertIn("PRIMARY-PREPARED producer=0000127e", SOURCE)
        self.assertIn("calls=0", SOURCE)
        self.assertIn("accept_call_boundary(pc, a7, a6", SOURCE)
        self.assertIn("classification=NOT-YET-CALLED", SOURCE)
        self.assertIn("s_c5_descriptor_lookup_receipt.arm_other(a7, a6, d4", SOURCE)
        self.assertIn("ns_c5_ptch_be32(a7)", SOURCE)
        self.assertNotIn("source=hidden-call-preimage", SOURCE)
        self.assertIn("only the already-authenticated PREPARED producer can be promoted here", SOURCE)
        self.assertIn("accept_entry(pc, a7, saved_return, a6,", SOURCE)
        self.assertIn("d4, stack_argument", SOURCE)
        self.assertIn("accept_return(pc, a7, a6, d4)", SOURCE)
        self.assertIn("accept_hidden_return(pc, a7, a6, d4)", SOURCE)
        self.assertIn("accept_other_return(pc, a7, a6, d4)", SOURCE)
        self.assertIn("hidden_success_words[]", SOURCE)
        self.assertIn("source=hidden-1284-success-path", SOURCE)
        self.assertIn("result=STRUCTURAL-NO-D0", SOURCE)
        self.assertIn("classification=DISTINCT-NOT-PRIMARY", SOURCE)
        self.assertIn("result=OBSERVED-NOT-INFERRED", SOURCE)
        self.assertIn("other is the distinct +702e invocation, never primary completion", SOURCE)


if __name__ == "__main__":
    unittest.main()
