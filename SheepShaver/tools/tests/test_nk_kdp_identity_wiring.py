#!/usr/bin/env python3
"""Source contract for the NanoKernel KDP identity seams (nk_kdp_identity.h).

The behavioural lanes (jit-test/run-nk-kdp-identity.sh, test_nk_kdp_identity)
drive the SDR1 handler and the ISI/DSI routes, but cannot reach the wiring that
only a booted guest, a Restart or a snapshot restore executes.  Deleting any of
these lines would otherwise fail nothing:

  - FlatPageList HLE callbacks refuse outside the kernel's translation context;
  - both WP3 seals (trap latch, RFI latch) are guarded by the kernel context;
  - Restart clears the identity; batch opcode vectors clear it with SDR1;
  - snapshot restore seeds it after CPU registers and before ss_mmu_load;
  - the SDR1 handler notes the write after the translation flush and before the
    EDP-frame stop, and late reconciliation runs at the SDR1 and DEC seams;
  - the ISI/DSI preflights admit through ns_nk_identity_route_kdp, not a bare
    SDR1 derivation.

Text shape only: it proves the lines exist in the right function and order, not
that they execute (that is the behavioural lanes' job, or UNMEASURED).
"""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src"
EXECUTE = (SRC / "kpx_cpu/src/cpu/ppc/ppc-execute.cpp").read_text()
GLUE = (SRC / "kpx_cpu/sheepshaver_glue.cpp").read_text()
GLUE_INTERNAL = (SRC / "kpx_cpu/sheepshaver_glue_internal.h").read_text()
RUNTIME = (SRC / "Unix/vm_snapshot_runtime.cpp").read_text()
ISI = (SRC / "kpx_cpu/guest_isi_live.cpp").read_text()
DSI = (SRC / "kpx_cpu/guest_dsi_live.cpp").read_text()


def body(text, signature):
    start = text.index(signature)
    brace = text.index("{", start)
    depth, i = 1, brace + 1
    while depth:
        depth += {"{": 1, "}": -1}.get(text[i], 0)
        i += 1
    return text[start:i]


class NkKdpIdentityWiring(unittest.TestCase):
    def assertBefore(self, text, first, second):
        self.assertIn(first, text)
        self.assertIn(second, text)
        self.assertLess(text.index(first), text.index(second), f"{first!r} must precede {second!r}")

    def test_low_alias_verification_waits_for_kernel_without_consuming_deadline(self):
        periodic = body(EXECUTE, "void ns_s1_periodic(void)")
        self.assertNotIn("s_s1.last_ms =", periodic)
        self.assertIn("ns_s1_verify_now(false, now)", periodic)
        verify = body(EXECUTE, "static void ns_s1_verify_now(")
        guard = verify.index("if (ready && !ns_nk_identity_kernel_context(st.sdr1))")
        retry = verify.index("return;", guard)
        deadline = verify.index("s_s1.last_ms =")
        check = verify.index("ns_s1_verify_range(")
        stop = verify.index('ns_s1_fail_stop("low-map-moved")')
        self.assertLess(retry, deadline)
        self.assertLess(deadline, check)
        self.assertLess(check, stop)
        self.assertIn("s1::VERIFY_NOT_READY", verify[guard:retry])

    def test_hle_flat_page_list_refuses_foreign_context(self):
        for sig, use in (
            ("static guest_tlb_page_list_status_t ns_xlate_page_list_cb(", "return ns_xlate_page_list_decode(sdr1,"),
            ("static bool ns_xlate_flat_page_list_info_cb(", "ns_nk_live_kdp_base(sdr1)"),
        ):
            fn = body(EXECUTE, sig)
            self.assertBefore(fn, "if (!ns_nk_identity_kernel_context(sdr1)) {", use)
            self.assertIn("ns_xlate_hle_foreign_refusal_note(", fn)

    def test_page_list_geometry_precedes_physical_reads(self):
        decode = body(EXECUTE, "static guest_tlb_page_list_status_t ns_xlate_page_list_decode(")
        self.assertBefore(decode, "kdp < RAMBase || (uint64_t)kdp + 0x6b4u > ram_top",
                          "vm_phys_read_memory_4(")

    def test_host_resolution_is_thread_classified(self):
        cls = body(EXECUTE, "static NsXlHostClass ns_xlate_host_classify(bool identified_reader, NsNkKernelMap id)")
        self.assertBefore(cls, "ns_nk_kdp_derive(live) == id.kdp", "ns_cpu_execution_tls_active()")
        self.assertIn("return identified_reader ? NS_XL_HOST_CPU_READER : NS_XL_HOST_CPU_SCOPE0;", cls)
        fn = body(EXECUTE, "static int ns_xlate_resolve_mac_logical(uint32_t ea, uint32_t *pa, bool identified_reader)\n{")
        self.assertIn("c == NS_XL_HOST_THREAD || c == NS_XL_HOST_CPU_READER", fn)
        self.assertIn("const NsNkKernelMap id = ns_nk_read_kernel(ns_nk_kdp_identity_state());", fn)
        missing = fn.index("id.kdp && !id.kernel_sdr1 && (foreign_reader || c == NS_XL_HOST_KERNEL_CONTEXT)")
        self.assertLess(fn.index("return -1;", missing), fn.index("ns_xlate_page_list_cb("))
        self.assertBefore(fn, "ns_xlate_page_list_decode(id.kernel_sdr1, id.kdp, addr,", "paged_mmu_translate(")
        self.assertBefore(fn, "id.accepts(st.sdr1)", "paged_mmu_translate(")
        self.assertIn("ns_xlate_host_live_note(c, ea);", fn)
        tail = body(EXECUTE, 'extern "C" uint32_t ns_xlate_host_tail(uint32_t addr, void *caller)')
        self.assertIn("ns_xlate_resolve_mac_logical(addr, &pa, false)", tail)
        direct = body(EXECUTE, 'extern "C" int ns_xlate_host_thread_pa(uint32_t ea, uint32_t *pa)\n{')
        self.assertIn("ns_xlate_resolve_mac_logical(ea, pa, true)", direct)

    def test_s1_low_raw_fetch_has_no_discarded_host_read(self):
        cpu = (SRC / "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
        guard = ("const uint32 raw_fetch_ea = (uint32)pc() ^ le_fetch_xor;\n"
                 "\t\t\tif (__builtin_expect(ns_s1_low_armed != 0, 0) && raw_fetch_ea < s1::LOW_END)\n"
                 "\t\t\t\topcode = ns_s1_fetch_word(raw_fetch_ea, (uint32)regs().msr);\n"
                 "\t\t\telse\n\t\t\t\topcode = vm_read_memory_4(raw_fetch_ea);")
        self.assertIn(guard, cpu)

    def test_wp3_seals_are_kernel_context_only(self):
        trap = body(GLUE, "static void ns_wp3_trap_latch_after_slow(uint32 sdr1, uint32 resolved_entry)\n{")
        self.assertBefore(trap, "if (!ns_nk_identity_kernel_context(sdr1))\n\t\treturn;",
                          "ns_wp3_trap_latch_try_seal(")
        rfi = body(EXECUTE, "void powerpc_cpu::execute_rfi(")
        guard = "ns_nk_identity_kernel_context(regs().sdr1))\n\t\tns_wp3_rfi_latch_try_seal_live("
        self.assertIn(guard, rfi)

    def test_restart_and_batch_reset(self):
        reset = body(GLUE, 'extern "C" void SheepResetNewWorldBootLatches(void)')
        self.assertIn("ns_nk_identity_reset_boot(ns_nk_kdp_identity_state());", reset)
        batch = body(GLUE_INTERNAL, "void reset_supervisor_for_test()")
        self.assertBefore(batch, "sdr1_reg() = 0;", "ns_nk_identity_reset_boot(ns_nk_kdp_identity_state());")

    def test_snapshot_seed_order(self):
        restore = body(RUNTIME, 'extern "C" bool ss_snapshot_complete_restore_on_cpu_thread(')
        self.assertBefore(restore, "ss_ppc_cpu_load(", "ss_snapshot_glue_seed_nk_identity(")
        self.assertBefore(restore, "ss_snapshot_glue_seed_nk_identity(", "ss_mmu_load(mmu_bytes")
        load = body(GLUE, 'extern "C" bool ss_snapshot_glue_apertures_load(const uint8_t *buf, size_t len)\n{')
        self.assertBefore(load, "if (!g_ss_nk_identity_seeded)", "ns_m18_irp_alias(")

    def test_sdr1_handler_order(self):
        start = EXECUTE.index("case powerpc_registers::SPR_SDR1: {", EXECUTE.index("void powerpc_cpu::execute_mtspr"))
        case = EXECUTE[start:EXECUTE.index("case powerpc_registers::SPR_SRR0:", start)]
        self.assertBefore(case, 'ns_xlate_flush("mtsdr1");', "ns_nk_identity_reconcile(nk_id, sdr1_before")
        self.assertBefore(case, "ns_nk_identity_reconcile(nk_id, sdr1_before", "ns_nk_identity_apply_late_relocation();")
        self.assertBefore(case, "ns_nk_identity_apply_late_relocation();", "ns_nk_identity_note_sdr1(")
        self.assertBefore(case, "ns_nk_identity_note_sdr1(", 'ns_xlate_fail_stop("wp3-edp-live-frame-changed")')
        self.assertIn("ns_nk_live_kdp_base(s)))", case)   # receipt prints what consumers read

    def test_dec_seam_reconciles(self):
        dec = body(GLUE, "bool sheepshaver_cpu::deliver_pending_dec_exception()")
        self.assertBefore(dec, "ns_nk_identity_reconcile(nk_id, sdr1_reg(), sprg_reg(0)",
                          "ns_nk_identity_apply_late_relocation();")

        self.assertBefore(dec, "ns_nk_identity_apply_late_relocation();",
                          "publish_before_dec_delivery(sdr1_reg());")

    def test_isi_dsi_admit_through_identity(self):
        for name, text in (("isi", ISI), ("dsi", DSI)):
            capture = body(text, "static " + ("GuestIsiLiveRejectCause" if name == "isi" else "GuestDsiLiveRejectCause")
                           + " capture_preflight(")
            page = "guest_data_mmu_live_capture_writable_ram_span(kdp, 0x1000u, &page)"
            self.assertBefore(capture, "ns_nk_identity_route_kdp(first.state.sdr1, first.sprg0)", page)
            self.assertBefore(capture, "captured.ewa.length() != kEwaLength", page)
            self.assertBefore(capture, page, "ns_nk_identity_reconcile(nk_id, first.state.sdr1, first.sprg0")
            self.assertNotIn("htab_origin - 0x2000u", text, name)


if __name__ == "__main__":
    unittest.main()
