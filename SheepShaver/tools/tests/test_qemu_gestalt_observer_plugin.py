#!/usr/bin/env python3
import pathlib
import unittest

SOURCE = (pathlib.Path(__file__).resolve().parents[1] / "qemu_oracle" / "qemu-gestalt-observer-plugin.c").read_text()


class QemuGestaltObserverPluginTest(unittest.TestCase):
    def test_default_inert_and_read_only(self):
        self.assertIn('getenv("NS_QEMU_GESTALT_OBSERVER")', SOURCE)
        self.assertIn("if (!g_enabled && !g_ptch_enabled && !g_final_selection_enabled) return 0", SOURCE)
        self.assertNotIn("qemu_plugin_write", SOURCE)

    def test_authenticates_trap_and_dr_register_contract(self):
        self.assertIn("#define GESTALT_TRAP 0xa1adu", SOURCE)
        self.assertIn('strcmp(d->name, "r8")', SOURCE)
        self.assertIn('strcmp(d->name, "r16")', SOURCE)
        self.assertIn('strcmp(d->name, "r24")', SOURCE)
        self.assertIn("read_word(pc - 2u, &opcode)", SOURCE)
        self.assertIn("pc == g_pending.continuation", SOURCE)
        self.assertIn("block_pc < 0x68060000u", SOURCE)
        self.assertIn("block_pc >= 0x68070000u", SOURCE)

    def test_bounded_two_sample_contract(self):
        self.assertIn("#define SAMPLE_CAP 2u", SOURCE)
        self.assertIn("g_flmp_n >= SAMPLE_CAP && g_vm_n >= SAMPLE_CAP", SOURCE)
        self.assertIn('verdict=%s', SOURCE)
        self.assertIn('"PASS" : "INCONCLUSIVE"', SOURCE)

    def test_ptch420_mode_is_exact_opt_in_and_read_only(self):
        self.assertIn('getenv("NS_QEMU_PTCH420_VM_OBSERVER")', SOURCE)
        self.assertIn('g_ptch_enabled = e && !strcmp(e, "1")', SOURCE)
        self.assertIn("PTCH_ATTEMPT_CAP 4u", SOURCE)
        self.assertNotIn("qemu_plugin_write", SOURCE)

    def test_ptch420_authenticates_dynamic_c5_lifecycle(self):
        for needle in (
                "GET_RESOURCE_TRAP 0xa9a0u", "PTCH_TYPE 0x70746368u",
                "ptch_words(pc)", "ptch_c5_origin(pc - 12u)",
                "read_word(sp, &id)", "read_long(sp + 2u, &type)",
                "ptch_handle_valid", "tag >> 24", "backlink != handle - syszone",
                "read_long(0x2a6u, &g_ptch.syszone)", "ptch_handle_reject_shape",
                "backlink_eq_handle_minus_syszone=%u",
                "ptch_jsr_entry_reject_shape", "return_eq_loader_plus20=%u",
                "stack-delta=UNAVAILABLE saved-return=exact",
                "PTCH_OFFSET_CAP 256u", "PTCH_TAIL_CAP 32u", "ptch_record_offset(r24)",
                "trajectory-tail r24_offsets=", "offset_dropped=%llu",
                'getenv("NS_QEMU_PTCH420_BYTE_WINDOWS")', "PTCH_BYTE_WINDOW_CAP 4u",
                "PTCH_BYTE_WINDOW_SIZE 80u", "ptch_emit_byte_windows()",
                "outside-authenticated-extent",
                "readable_range(mp, extent)", "read_prefix_hash(mp, extent",
                "opcode == 0x4e90u && next == 0x4cdfu",
                "payload_return != g_ptch.loader + 0x20u",
                "opcode == GESTALT_TRAP", "d0 == SEL_VM",
                "pc != g_ptch.vm_continuation", "g_ptch.vm_entry_a0",
                "vm-result err=%04x attrs=%08x"):
            self.assertIn(needle, SOURCE)

    def test_ptch420_summary_keeps_heap_identity_nonportable(self):
        summary = SOURCE[SOURCE.index("[QEMU-PTCH420] summary"):]
        self.assertIn("extent=%u prefix_hash=%08x", summary)
        self.assertNotIn("handle=%08x", summary)
        self.assertNotIn("mp=%08x", summary)

    def test_ptch420_ladder_is_relative_and_observation_only(self):
        self.assertIn("struct ptch_landmark", SOURCE)
        self.assertIn("pc_offset=%08x", SOURCE)
        self.assertIn("ptch_record_landmark(pc, opcode, next)", SOURCE)
        self.assertIn("PTCH_LANDMARK_COUNT", SOURCE)
        self.assertIn("g_ptch.landmark_hits", SOURCE)
        self.assertIn("postinit-trajectory armed offset=000076cc", SOURCE)
        self.assertIn("postinit-trajectory r24_offsets=", SOURCE)

    def test_payload_132c_reads_live_a0_through_guest_vaddr_api(self):
        for needle in (
                "PTCH_A0_BYTE_OFFSET 0x132cu", "PTCH_A0_BYTE_OPCODE 0x4a10u",
                "g_ptch.state != PTCH_PAYLOAD",
                "pc != g_ptch.mp + PTCH_A0_BYTE_OFFSET",
                "opcode != PTCH_A0_BYTE_OPCODE", "read_reg32(g_r16",
                "read_byte(g_ptch.a0_byte_addr", "qemu_plugin_read_memory_vaddr",
                "guest-vaddr-byte=%02x", "guest-vaddr-read-failed",
                "a0_byte=%s", "a0_byte_hits=%u"):
            self.assertIn(needle, SOURCE)
        self.assertNotIn("qemu_plugin_write", SOURCE)

    def test_selector0_bridge_is_chain_owned_ordered_and_not_an_abi_claim(self):
        for needle in (
                '"qemu-selector0-bridge-state.h"', "ptch_selector0_arm",
                "g_selector0_chain_stage", "pc == g_ptch.mp + 0x76ecu",
                "g_selector0_provider + 0x30u", "0x226f, 0x0004",
                "0x7000, 0xfe06, 0x4e75",
                "0x00f18640u", "0x00f18c28u", "0x00f18c2cu",
                "0x00f187bcu", "0x00f187c0u", "0x00f187c8u", "0x00f18800u",
                "g_r10", "g_r3", "selector0_continuation_cb",
                "saved-r10=6806da60", "retirement=2c03ffff",
                "services-read", "provider-slot-read", "a2-reg-read",
                "a2-provider-slot-read", "provider-prefix-read",
                "wrapper-word-read", "wrapper-register-read", "wrapper-stack-read",
                "entry-word-read", "r10-reg-read", "nk-word-read",
                "retirement-word-read", "r3-reg-read", "first_reject_reason=%s",
                "first_unavailable_reason=%s", "SELECTOR0-BRIDGE rejected stage=%s",
                "provider-relation", "provider-prefix", "wrapper-call", "wrapper-word",
                "selector-r3", "stack-buffer", "stack-count", "arm-state",
                "pending-duplicate", "pending-generation", "entry-r3-reg-read",
                "entry-word", "entry-r10", "landmark-word", "retire-result",
                "no-forge=read-only-no-abi-claim"):
            self.assertIn(needle, SOURCE)
        self.assertNotIn("selector0_abi", SOURCE)
        self.assertNotIn("qemu_plugin_write", SOURCE)

    def test_selector0_entry_word_is_read_only_in_native_callback(self):
        arm = SOURCE[SOURCE.index("static void ptch_selector0_arm"):
                     SOURCE.index("static void selector0_ppc_exec_cb")]
        callback = SOURCE[SOURCE.index("static void selector0_ppc_exec_cb"):
                          SOURCE.index("static void selector0_continuation_cb")]
        self.assertNotIn("read_long(0x00f18640u", arm)
        self.assertNotIn("entry_word", arm)
        self.assertIn("ns_qs0b_pending_owner(&g_selector0_bridge)", arm)
        self.assertNotIn("read_reg32(g_r8", arm)
        self.assertIn("if (pc == 0x00f18640u)", callback)
        self.assertIn("read_long(pc, &word)", callback)
        self.assertIn('selector0_unavailable("entry", NS_QS0B_UNAVAIL_ENTRY_WORD', callback)
        self.assertIn("read_reg32(g_r3, &r3)", callback)
        self.assertIn("ns_qs0b_commit_pending_entry(&g_selector0_bridge, pc, word, r10, r3)", callback)
        self.assertLess(callback.index("if (pc == 0x00f18640u)"),
                        callback.index("read_long(pc, &word)"))

    def test_provider_loop_pairs_the_live_service_relation(self):
        for needle in (
                'getenv("NS_QEMU_PTCH420_PROVIDER_LOOP_RECEIPT")',
                "read_long(0x0cf0u, &services)",
                "read_long(services + 0x4cu, &provider)",
                "provider_range_hits", "PROVIDER-RANGE provider=",
                "d0=%08x d5=%08x d6=%08x d7=%08x",
                "INIT-RETURN offset=%08x d0=%08x d6_before=%08x",
                "PROVIDER-CALL armed", "PROVIDER-CALL entry",
                "g_ptch.provider_call_return = g_ptch.mp + 0x76eeu",
                "if (!g_ptch.provider_valid) return;",
                "g_ptch.provider = provider;", "g_ptch.provider_valid = 1;",
                "r24 != provider + 0x4cu", "0x48e7, 0x0708",
                "PROVIDER-LOOP provider="):
            self.assertIn(needle, SOURCE)

    def test_c5_stack_bridge_is_bounded_to_the_authenticated_payload(self):
        for needle in (
                "PTCH_C5_BRIDGE_COUNT 4u", "g_ptch_c5_bridge_pcs",
                "ptch_record_c5_stack_bridge(pc)",
                "g_ptch.state != PTCH_PAYLOAD",
                "g_ptch.payload_sp", "C5-STACK-BRIDGE",
                "C5-stack-window; no ownership claim"):
            self.assertIn(needle, SOURCE)

    def test_c5_inner_call_requires_producer_target_and_return(self):
        for needle in (
                "PTCH_INNER_IDLE, PTCH_INNER_JSR, PTCH_INNER_TARGET",
                "ptch_inner_call_receipt(pc, opcode)",
                "pc != 0x50008b30u", "opcode != 0x4e90u",
                "a0 != 0x50092060u", "pc != 0x50092060u",
                "saved != 0x50008b32u", "g_ptch.inner_target_sp + 4u",
                "[QEMU-PTCH420] INNER-CALL"):
            self.assertIn(needle, SOURCE)

    def test_fast_activation_stops_broad_polling_after_c5_authentication(self):
        for needle in (
                'getenv("NS_QEMU_PTCH420_FAST_ACTIVATION")',
                "ptch_fast_bridge_exec_cb", "680688bcu", "680688c0u",
                "680688c4u", "g_ptch.payload_sp", "r22 + 8u",
                "FAST-ACTIVATION", "fast_bridge_inner_continuations",
                "inner-continuation=50008b32",
                "g_fast_bridge && g_ptch.state == PTCH_PAYLOAD"):
            self.assertIn(needle, SOURCE)
    def test_vm_selector_census_is_default_inert_and_content_authenticated(self):
        """#1151 $FE06 selector census: gated, read-only, and shape-checked.

        Three properties, each of which a discarded QEMU run proved necessary:
        it must be default-off; it must edge-detect the 68k PC (the DR pins r24
        across the whole trap, so per-block sampling over-counts by ~5000x);
        and it must authenticate the stub by `moveq #N,d0` + live d0 == N plus
        the stub-0 byte signature, NOT by requiring an `rts` after the trap --
        selectors 0x0a/0x0b store their result first, and requiring the rts
        dropped the busiest selector in the run.
        """
        self.assertIn('getenv("NS_QEMU_VM_SELECTOR_CENSUS")', SOURCE)
        census = SOURCE[SOURCE.index("static void vmsel_census"):
                        SOURCE.index("static void ptch_exec_cb")]
        self.assertIn("if (pc == g_vmsel_last_pc) return;", census)
        self.assertIn("if ((prev & 0xff00u) != 0x7000u)", census)
        self.assertIn("if (d0 != (uint32_t)(prev & 0x00ffu))", census)
        self.assertIn("vmsel_anchor_table(pc)", census)
        self.assertIn("++g_vmsel_offtable", census)
        self.assertNotIn("0x4e75u", census)
        anchor = SOURCE[SOURCE.index("static void vmsel_anchor_table"):
                        SOURCE.index("/* Bound the SELECTOR VOCABULARY")]
        self.assertIn("0x226fu,0x0004u,0x206fu,0x0008u,0x7000u,0xfe06u,0x4e75u", anchor)
        self.assertIn("note=absence-is-not-proof-of-non-issue", SOURCE)

    def test_semantic_trajectory_is_authenticated_bounded_and_relocation_neutral(self):
        for needle in (
                'getenv("NS_QEMU_PTCH420_SEMANTIC_TRAJECTORY")',
                'g_semantic_enabled = e && !strcmp(e, "1")',
                "g_ptch.extent != 31776u", "g_ptch.prefix_hash != 0xd5e69250u",
                "SEM_TAIL_CAP 1000000u", "off != 0x4c58u",
                "off == 0x4ca8u",
                'sem_require_a7(g_sem.wrapper_a7, "wrapper-rts-ready")',
                'sem_require_a7(g_sem.wrapper_a7 + 4u, "handler-resume")',
                'sem_require_a7(g_sem.wrapper_a7 + 6u, "handler-rts-ready")',
                'sem_require_a7(g_sem.wrapper_a7 + 10u, "first-outside")',
                '"selector12-helper-result"', '"selector12-wrapper-rts-ready"',
                '"continuation-first-outside"', '"interrupt-service"',
                '"defer-selector0"', '"critical-acquire"',
                '"defer-selector1"', '"critical-release"', '"resume-783a"',
                "off == 0x4728u || off == 0x4740u", "route=%u",
                "read_long(sp + 4u, &selector)",
                "close_chain=defer0-acquire-defer1-release-resume783a",
                "anchor=ptch420-post-selector13", "pc_convention=r24-pc-plus-2",
                "const unsigned closed = g_sem.stage == 13u",
                "(d0 & 0xffffu) == 0u", "(a0 & 1u) != 0u", "(a0 & 8u) != 0u",
                "if (!identity || !g_sem.active || !g_sem.vm_success) return",
                '"liveness=1 read_fail=%u',
                "sem_record(r24)", "sem_emit_summary()"):
            self.assertIn(needle, SOURCE)
        self.assertNotIn('"vector22-stub"', SOURCE)
        self.assertNotIn('"vector26-stub"', SOURCE)
        self.assertNotIn("post-ata856", SOURCE)
        self.assertNotIn("qemu_plugin_write", SOURCE)


if __name__ == "__main__":
    unittest.main()
