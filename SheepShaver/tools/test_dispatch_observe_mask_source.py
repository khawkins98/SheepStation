"""Source contract for the dispatch observer mask (#2927 WP5 C1).

The AArch64 JIT block dispatcher (powerpc_cpu::execute) runs its default-off
observers only when g_dispatch_observe_mask is non-zero, from three cold
lambdas (dobs_site1, dobs_site2, dobs_verify_post).  The failure this change
invites is an armed observer going silently blind: its call moved to the cold
path, but nothing sets the mask when it arms.  This test fails when

  * a call in a cold lambda is neither a mapped observer (with a mask bit), a
    pinned default-on item, nor a known helper (a new observer needs a bit);
  * a bit has no header enum value or no "could act" read in
    ns_dispatch_observe_peek();
  * a state write that can turn an observer on is outside that observer's own
    lazy latch and is not followed by ns_dispatch_observe_arm(<its bit>);
  * an observer test or call appears on an inline fast path;
  * the inline default-on items differ in text or order from their copies in
    the cold lambdas, or the cold lambdas lose their original order;
  * the inline fast-edge statement list changes (#2927 C4 design risk 2: a
    later inline dispatch path must not skip any of these).

What it does NOT establish: that a latch the peek reads is the one the gate
function tests at run time beyond the name match below, or that an observer
works when armed.  The forced self-check (NS_DISPATCH_OBSERVE_FORCE=1) and
each observer's own ARMED receipt cover the run-time side.

Run: python3 -m unittest test_dispatch_observe_mask_source
"""

import re
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import lane_source_model as LSM  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "src"
CPU = SRC / "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp"
HEADER = SRC / "include/ns_dispatch_observe.h"

# observer call (or gate token) in the cold lambdas -> mask bit
OBSERVER_CALLS = {
    "ns_iwindow_armed": "IWIN", "ns_iwindow_force_interp": "IWIN",
    "ns_rage128ps_producer_force_interp": "RAGE128PS",
    "v0213_ata_request_armed": "V0213", "v0213_ata_request_block_has_target": "V0213",
    "ns_post_mr_enabled": "POST_MR", "ns_post_mr_block_needs_exact": "POST_MR",
    "ns_post_mr_boundary": "POST_MR",
    "ns_fl_fetch_note": "FL_FETCH", "ns_q7_pc_note": "Q7",
    "ns_seed_mem_check_pc": "SEED",
    "ns_checkpoint_snapshot_armed": "SNAPSHOT", "ns_checkpoint_maybe_snapshot": "SNAPSHOT",
    "ns_fe06_symmetric_poll": "FE06",
    "ns_vm_payload_cached_hook_armed": "PAYLOAD", "ns_vm_payload_outcome_poll": "PAYLOAD",
    "ns_m18_block_observers_armed": "BLOCK_OBS",
    "PkBlockHook": "PK", "ns_bombpc_record": "BOMBPC",
    "ns_m18_mixedmode_resume_join": "MIXEDMODE",
    "ns_m18_xcur_first_68k_join": "XCUR",
    "probe68k_check": "PROBE68K", "ns_nm_trace_check": "NM_TRACE",
    "ns_2043_fetch_check": "F2043", "jsrl_record": "JSRL", "fw_record": "FW",
    "dw_record": "DW", "vh_record": "VH", "vmcs_record": "VMCS",
    "ns_boot_phase_68k_armed": "BOOT_PHASE", "ns_boot_phase_68k_check": "BOOT_PHASE",
    "iring_check_enabled": "IRING", "iring_jit_block": "IRING",
    "ns_m18_ata_accept_enabled": "ATA_ACCEPT", "ns_m18_ata_accept_block": "ATA_ACCEPT",
    "ns_runtime_pc_observe": "RUNTIME_PC",
    "ns_probe_pc_arm": "PROBE_PC", "probe_should_log": "PROBE_PC",
    "ns_m18_probe_emit_field": "PROBE_PC",
    "ns_wp4_ext_observe_native": "WP4_EXT",
    "ns_wp4_dec_boundary": "WP4_DEC_FRAME",
    "ns_wp4_program_before": "WP4_PROGRAM", "ns_wp4_program_after": "WP4_PROGRAM",
    "jit_profile_now": "JIT_PROFILE",
    "ns_icount_verify": "ICOUNT_VERIFY", "ns_icount_verify_dispatch": "ICOUNT_VERIFY",
}
# calls made only under `if (block_observers)`: the BLOCK_OBS bit covers them
BLOCK_OBS_BANK = {
    "r24ring_record", "psc_record", "sel12_record", "ns_m18_mpp_consumer_trace",
    "ns_dr_r24_alloc_snapshot", "ns_m18_nrkey_dump", "ns_m18_zonewalk_check",
    "ns_m18_allocreq_dump", "ns_m18_emdn_dump", "a7trace_record", "reach_latch_record",
    "ns_vm_postpublish_aline_context", "ns_vm_postpublish_continuation_tuple",
    "ns_vm_organic_gestalt", "ns_m18_nr_dump", "ns_m18_wildtrap", "ns_m18_excentry",
    "ns_m18_nulltarget", "ns_m18_ndrv_walk_trace", "ns_m18_nr_trap", "ns_m18_cfm_connect",
    "ns_m18_cfm_canary", "ns_m18_cfm_canary2", "ns_m18_cfm_canary3", "ns_m18_cfm_canary4",
    "ns_m18_nrlib_pef_finalize", "ns_m18_cfm_nrlib_byname", "ns_m18_cfm_nrlib_pumptest",
    "ns_m18_cfm_romlib_connect", "ns_m18_nr_usb_populate", "ns_m18_gsl_census",
    "ns_m18_shim_census", "ns_m18_driver_install_census", "ns_m18_r100_ndrv_identity",
    "ns_m18_ati_mode_census", "ns_m18_driver_match_census", "ns_m18_driver_irq_census",
    "ns_m18_r100_pixmap_handoff", "ns_m18_rage128ps_selected_sink",
    "ns_m18_r100_conversion_probe", "ns_m18_r100_copy_alias_probe",
    "ns_m18_r100_blockmove_join", "ns_m18_rage128_qd_copy", "ns_m18_r100_qd_copy_census",
    "ns_m18_cfm_rootconnect", "ns_m18_v0213_interrupt_attach_block", "snap68k_check",
    "ns_m18_c5_fetch_check", "ns_m18_boot3_tail_reach_check",
    "ns_m18_boot3_transaction_check", "ns_m18_c5_ptch_check", "ns_m18_vm_movem_frame_check",
    "t68k_trace", "ns_m18_accl_identity_check", "ns_m18_nr_demand_check",
    "ns_m18_exit_shell_check", "ns_m18_atrap_hist_check", "probe68k_state",
    "ns_bootstate_poll", "dtrace_block_entry_check", "ns_m18_cfm_resolve_log",
}
# gate tokens (not calls) the cold lambdas test -> bit
OBSERVER_TOKENS = {
    "iwin": "IWIN", "iwin2": "IWIN", "jit_verify_enabled": "JIT_VERIFY",
    "ns_fl_fetch_on": "FL_FETCH", "ns_q7_on": "Q7", "chain_log_enabled": "CHAIN_LOG",
    "s_seed_count": "SEED", "snap_armed": "SNAPSHOT", "snap_armed2": "SNAPSHOT",
    "s_c5_fe06_helper_receipt": "FE06", "g_pk_block_hook_state": "PK",
    "s_bombpc_state": "BOMBPC", "s_probe68k_state": "PROBE68K",
    "s_nm_trace_state": "NM_TRACE", "s_2043_fetch_state": "F2043",
    "s_jsrl_state": "JSRL", "s_fw_state": "FW", "s_dw_state": "DW", "s_vh_state": "VH",
    "s_vmcs_state": "VMCS", "s_probe_count": "PROBE_PC",
    "jit_profile_enabled": "JIT_PROFILE",
}
# default-on items: run on both paths, copied byte-for-byte, in this order
DEFAULT_ON_CALLS = ["ns_m18_instruction_arena_pc", "ns_mrt_arena_resume", "ns_mrt_vec_dispatch",
                    "ns_vm_selector_census_observe", "ns_progress_hwm_record",
                    "ns_dr_r24_live", "ns_dr68k_first_check", "ns_nk_copy_entry_audit"]
# calls in the cold lambdas that are neither observers nor default-on items
HELPERS = {"ns_dispatch_observe_settle", "ns_dispatch_observe_settle_cold", "ns_dispatch_observe_cold", "dobs_site1", "dobs_site2", "regs_ptr", "gpr", "lr", "ctr", "cr", "get", "pc",
           "fn", "ppc_jit_invoke", "memcpy", "ppc_jit_aarch64_lookup_n_insns", "fprintf", "fflush", "getenv",
           "atoi", "sscanf", "vm_read_memory_4", "decode", "execute", "memcmp", "xer",
           "get_ca", "get_ov", "get_so", "fpr", "vr", "guest_range_ok", "__attribute__",
           "__builtin_expect", "regs", "force_exact", "ns_m18_zone_rdword"}

# bit -> (state variable written by the gate, functions allowed to latch it).
# A write elsewhere that can make it non-zero must be followed by
# ns_dispatch_observe_arm(NS_DOBS_<bit>) within ARM_WINDOW lines.
STATE = {
    "IJIT": ("s_ijit_owner_runtime_state", {"ns_m18_ijit_owner_armed"}),
    "RAGE128PS": ("s_rage128ps_producer_enabled", {"ns_rage128ps_producer_armed"}),
    "V0213": ("s_v0213_ata_request_state", {"v0213_ata_request_armed"}),
    "POST_MR": ("s_post_mr_armed", {"ns_post_mr_enabled"}),
    "SEED": ("s_seed_count", {"ns_seed_mem_ensure_parsed"}),
    "PAYLOAD": ("s_vm_payload_outcome_enabled", {"ns_vm_payload_outcome_resolve"}),
    "PK": ("g_pk_block_hook_state", {"PkBlockHook"}),
    "BOMBPC": ("s_bombpc_state", {"ns_bombpc_enabled"}),
    "MIXEDMODE": ("s_mixedmode_resume_pending", set()),
    "PROBE68K": ("s_probe68k_state", {"probe68k_check"}),
    "NM_TRACE": ("s_nm_trace_state", {"ns_nm_trace_arm", "ns_nm_trace_check"}),
    "F2043": ("s_2043_fetch_state", {"ns_2043_fetch_check"}),
    "JSRL": ("s_jsrl_state", {"jsrl_record"}),
    "FW": ("s_fw_state", {"fw_record"}),
    "DW": ("s_dw_state", {"dw_init"}),
    "VH": ("s_vh_state", {"vh_init"}),
    "VMCS": ("s_vmcs_state", {"vmcs_init"}),
    "BOOT_PHASE": ("s_boot_phase_68k_state", {"ns_boot_phase_68k_armed"}),
    "IRING": ("s_iring_enabled", {"iring_init_once"}),
    "PROBE_PC": ("s_probe_count", {"ns_probe_pc_arm"}),
    "FL_FETCH": ("ns_fl_fetch_on", set()),
    "Q7": ("ns_q7_on", set()),
    "JIT_PROFILE": ("jit_profile_enabled", set()),
    "RUNTIME_PC": ("s_runtime_pc_enabled_state", {"ns_runtime_pc_enabled"}),
    "BLOCK_OBS": ("s_m18_block_observers_state", {"ns_m18_block_observers_armed"}),
    "XCUR": ("s_m18_xcur_join_armed", {"ns_m18_xcur_first_68k_join"}),
    "ATA_ACCEPT": ("s_m18_ata_accept_state", {"ns_m18_ata_accept_enabled"}),
    # #2927 C4 step 3a: a route bit, not an observer.  Its state is the published Ticks
    # producer PC (rom_patches.cpp, written before guest launch); every non-zero publication
    # must arm the bit so a settle that ran earlier cannot leave it clear.
    "GUEST_TICKS": ("g_guest_ticks_instruction_r24", set()),
}
# bits whose state is not a plain variable assignment: each named site must arm
ARM_SITES = {
    "WP4_DEC_FRAME": [("include/wp4_dec_frame.h", "pending_boundary.store(true);")],
    "WP4_EXT": [("kpx_cpu/src/cpu/ppc/ppc-execute.cpp", "++deliveries;\n\tactive = true;")],
    "FE06": [("kpx_cpu/src/cpu/ppc/ppc-cpu.cpp", "s_c5_fe06_helper_receipt.arm("),
             ("kpx_cpu/src/cpu/ppc/ppc-cpu.cpp", "s_fe06_segment_digest.begin(")],
    "ICOUNT_VERIFY": [("kpx_cpu/src/cpu/ppc/ppc-cpu.cpp",
                       "ns_icount_arm_once(ppc_jit_aarch64_blocks_compiled());")],
    "PROBE68K": [("kpx_cpu/src/cpu/ppc/ppc-cpu.cpp", "s_probe68k_state = -1;\n")],
}
# latches that live in execute() itself (aliases of file-scope state)
EXECUTE_LATCHED = {"IWIN", "SNAPSHOT", "CHAIN_LOG", "JIT_VERIFY", "JIT_PROFILE"}
ARM_WINDOW = 6
# Every C/C++ source under SheepShaver/src, symlinked files included (mutant a:
# a new arming write in a file outside a fixed list survived).  Symlinked
# directories are walked too; duplicates are removed by resolved path.
def write_files():
    import os
    seen, out = set(), []
    for dirpath, _dirs, files in os.walk(SRC, followlinks=True):
        for f in files:
            if f.endswith((".cpp", ".c", ".h", ".hpp", ".inc", ".mm")):
                path = Path(dirpath) / f
                real = path.resolve()
                if real in seen or not real.is_file():
                    continue
                seen.add(real)
                out.append(path)
    return sorted(out)

# #2927 C4 design risk 2: every statement on the inline block-to-block fast
# edge that is NOT behind the mask.  A later inline dispatch path that skips
# the C dispatcher must account for each of these; changing this list is a
# deliberate act.
FAST_EDGE_INLINE_CALLS = [
    "ns_m18_vm_shadow_consume_jit_flush",          # VM-shadow/vec-gate/NK-split/FL flush + FL tick
    "guest_instruction_jit_live_route_enabled",    # one-way instruction-route latch (machine)
    "ns_m18_instruction_arena_pc",
    "NS_PPC_LE_DIVERT",                           # LE must leave native dispatch
    "ns_s1_fetch_phys_low",                        # #1621 S1 divert (+ S1 cache flush flag)
    "ns_xlate_jit_fetch_class",                    # only while ns_xlate_requested
    "ns_dispatch_observe_load",                    # mask read 1: ijit forced-exact route
    "ns_m18_ijit_owner_armed", "force_exact",      # only while the IJIT bit is set
    "ppc_jit_aarch64_xlate_lookup", "ppc_jit_aarch64_xlate_prepare",
    # (#2210: ns_test_native_ab_fast_route left both edges with the research route.)
    "ppc_jit_aarch64_lookup_fast",
    "ppc_jit_aarch64_ilk_verify_note",             # #3218 shadow verify grader, only while a prediction is pending
    "ppc_jit_aarch64_compile",                     # miss path only
    "ns_fl_fetch_note", "ns_q7_pc_note",           # miss path only (after a compile), left inline
    "ppc_jit_aarch64_xlate_done",
    "ns_dispatch_observe_load",                    # mask read 2: the cold observer path
    "ns_dispatch_observe_cold",                    # #2927 C4 3a: ticks route bit alone stays hot
    "dobs_site2",
    "ns_m18_instruction_arena_pc", "ns_mrt_arena_resume", "ns_mrt_vec_dispatch",  # MemRetry
    "ns_vm_selector_census_observe",               # harness-armed selector census
    "ns_progress_hwm_record",                      # PROGRESS-HWM (default on)
    "ns_dr_r24_live", "ns_dr68k_first_check",      # #2848 first DR 68k marker
    "ns_nk_copy_entry_audit",                      # PC-keyed (two compares inline)
    "ppc_jit_invoke",                              # the block (D8..D15 ABI wrapper, #36 Item #9)
]


TRIVIAL = {"pc", "regs", "regs_ptr", "gpr", "__builtin_expect"}


# Full ordered observer + default-on call list of each cold lambda (#2951
# red-team mutant b: deleting one observer call from both lambdas survived the
# set-based checks).  Derived at the C1 tip, whose order was checked against the
# pre-C1 dispatch sites on origin/main 04d83d0c2 and 192560787.  Regenerate only
# for a deliberate change, and say so in the PR.
COLD_SITE1_CALLS = [
    "ns_iwindow_armed", "ns_iwindow_force_interp", "ns_rage128ps_producer_force_interp",
    "v0213_ata_request_armed", "v0213_ata_request_block_has_target", "ns_post_mr_enabled",
    "ns_post_mr_block_needs_exact", "ns_m18_instruction_arena_pc", "ns_mrt_arena_resume",
    "ns_mrt_vec_dispatch", "ns_fl_fetch_note", "ns_q7_pc_note", "ns_seed_mem_check_pc",
    "ns_checkpoint_snapshot_armed", "ns_checkpoint_maybe_snapshot", "ns_post_mr_boundary",
    "ns_vm_selector_census_observe", "ns_fe06_symmetric_poll",
    "ns_vm_payload_cached_hook_armed", "ns_vm_payload_outcome_poll",
    "ns_m18_block_observers_armed", "r24ring_record", "psc_record", "sel12_record",
    "ns_m18_mpp_consumer_trace", "ns_dr_r24_alloc_snapshot", "ns_m18_nrkey_dump",
    "ns_m18_zonewalk_check", "ns_m18_allocreq_dump", "ns_m18_emdn_dump",
    "ns_progress_hwm_record", "PkBlockHook", "ns_bombpc_record", "a7trace_record",
    "reach_latch_record", "ns_vm_postpublish_aline_context",
    "ns_vm_postpublish_continuation_tuple", "ns_vm_organic_gestalt", "ns_m18_nr_dump",
    "ns_m18_wildtrap", "ns_m18_excentry", "ns_m18_nulltarget", "ns_m18_ndrv_walk_trace",
    "ns_m18_nr_trap", "ns_m18_cfm_connect", "ns_m18_cfm_canary", "ns_m18_cfm_canary2",
    "ns_m18_cfm_canary3", "ns_m18_cfm_canary4", "ns_m18_nrlib_pef_finalize",
    "ns_m18_cfm_nrlib_byname", "ns_m18_cfm_nrlib_pumptest", "ns_m18_cfm_romlib_connect",
    "ns_m18_nr_usb_populate", "ns_m18_gsl_census", "ns_m18_shim_census",
    "ns_m18_driver_install_census", "ns_m18_r100_ndrv_identity", "ns_m18_ati_mode_census",
    "ns_m18_driver_match_census", "ns_m18_driver_irq_census", "ns_m18_r100_pixmap_handoff",
    "ns_m18_rage128ps_selected_sink", "ns_m18_r100_conversion_probe",
    "ns_m18_r100_copy_alias_probe", "ns_m18_r100_blockmove_join", "ns_m18_rage128_qd_copy",
    "ns_m18_r100_qd_copy_census", "ns_m18_cfm_rootconnect",
    "ns_m18_v0213_interrupt_attach_block", "snap68k_check", "ns_m18_c5_fetch_check",
    "ns_m18_boot3_tail_reach_check", "ns_m18_boot3_transaction_check", "ns_m18_c5_ptch_check",
    "ns_m18_vm_movem_frame_check", "t68k_trace", "ns_m18_accl_identity_check",
    "ns_m18_nr_demand_check", "ns_m18_exit_shell_check", "ns_m18_atrap_hist_check",
    "probe68k_state", "ns_m18_mixedmode_resume_join", "ns_m18_xcur_first_68k_join",
    "ns_dr_r24_live", "ns_dr68k_first_check", "probe68k_check", "ns_nm_trace_check",
    "ns_2043_fetch_check", "jsrl_record", "fw_record", "dw_record", "vh_record", "vmcs_record",
    "ns_boot_phase_68k_armed", "ns_boot_phase_68k_check", "ns_bootstate_poll",
    "iring_check_enabled", "iring_jit_block", "dtrace_block_entry_check",
    "ns_m18_ata_accept_enabled", "ns_m18_ata_accept_block", "ns_m18_cfm_resolve_log",
    "ns_runtime_pc_observe", "ns_probe_pc_arm", "probe_should_log", "ns_m18_probe_emit_field",
    "ns_nk_copy_entry_audit", "ns_wp4_ext_observe_native", "ns_wp4_dec_boundary", "ns_wp4_program_before",
    "jit_profile_now", "jit_profile_now",
    "ns_icount_verify", "ns_icount_verify_dispatch", "ns_wp4_program_after",
]
COLD_SITE2_CALLS = [
    "ns_iwindow_armed", "ns_iwindow_force_interp", "ns_rage128ps_producer_force_interp",
    "v0213_ata_request_armed", "v0213_ata_request_block_has_target", "ns_post_mr_enabled",
    "ns_post_mr_block_needs_exact", "ns_m18_instruction_arena_pc", "ns_mrt_arena_resume",
    "ns_mrt_vec_dispatch", "ns_fl_fetch_note", "ns_q7_pc_note", "ns_seed_mem_check_pc",
    "ns_checkpoint_snapshot_armed", "ns_checkpoint_maybe_snapshot", "ns_post_mr_boundary",
    "ns_vm_selector_census_observe", "ns_fe06_symmetric_poll",
    "ns_vm_payload_cached_hook_armed", "ns_vm_payload_outcome_poll",
    "ns_m18_block_observers_armed", "r24ring_record", "psc_record", "sel12_record",
    "ns_m18_mpp_consumer_trace", "ns_dr_r24_alloc_snapshot", "ns_m18_nrkey_dump",
    "ns_m18_zonewalk_check", "ns_m18_allocreq_dump", "ns_m18_emdn_dump",
    "ns_progress_hwm_record", "PkBlockHook", "ns_bombpc_record", "a7trace_record",
    "reach_latch_record", "ns_vm_postpublish_aline_context",
    "ns_vm_postpublish_continuation_tuple", "ns_vm_organic_gestalt", "ns_m18_nr_dump",
    "ns_m18_wildtrap", "ns_m18_excentry", "ns_m18_nulltarget", "ns_m18_ndrv_walk_trace",
    "ns_m18_nr_trap", "ns_m18_cfm_connect", "ns_m18_cfm_canary", "ns_m18_cfm_canary2",
    "ns_m18_cfm_canary3", "ns_m18_cfm_canary4", "ns_m18_nrlib_pef_finalize",
    "ns_m18_cfm_nrlib_byname", "ns_m18_cfm_nrlib_pumptest", "ns_m18_cfm_romlib_connect",
    "ns_m18_nr_usb_populate", "ns_m18_gsl_census", "ns_m18_shim_census",
    "ns_m18_driver_install_census", "ns_m18_r100_ndrv_identity", "ns_m18_ati_mode_census",
    "ns_m18_driver_match_census", "ns_m18_driver_irq_census", "ns_m18_r100_pixmap_handoff",
    "ns_m18_rage128ps_selected_sink", "ns_m18_r100_conversion_probe",
    "ns_m18_r100_copy_alias_probe", "ns_m18_r100_blockmove_join", "ns_m18_rage128_qd_copy",
    "ns_m18_r100_qd_copy_census", "ns_m18_cfm_rootconnect",
    "ns_m18_v0213_interrupt_attach_block", "snap68k_check", "ns_m18_c5_fetch_check",
    "ns_m18_boot3_tail_reach_check", "ns_m18_boot3_transaction_check", "ns_m18_c5_ptch_check",
    "ns_m18_vm_movem_frame_check", "t68k_trace", "ns_m18_accl_identity_check",
    "ns_m18_nr_demand_check", "ns_m18_exit_shell_check", "ns_m18_atrap_hist_check",
    "probe68k_state", "ns_m18_mixedmode_resume_join", "ns_m18_xcur_first_68k_join",
    "ns_dr_r24_live", "ns_dr68k_first_check", "probe68k_check", "ns_nm_trace_check",
    "ns_2043_fetch_check", "jsrl_record", "fw_record", "dw_record", "vh_record", "vmcs_record",
    "ns_boot_phase_68k_armed", "ns_boot_phase_68k_check", "ns_bootstate_poll",
    "iring_check_enabled", "iring_jit_block", "dtrace_block_entry_check",
    "ns_m18_ata_accept_enabled", "ns_m18_ata_accept_block", "ns_m18_cfm_resolve_log",
    "probe_should_log", "ns_m18_probe_emit_field", "ns_nk_copy_entry_audit",
    "ns_wp4_ext_observe_native", "ns_wp4_dec_boundary", "ns_wp4_program_before", "ns_icount_verify",
    "ns_icount_verify_dispatch", "ns_wp4_program_after",
]

# The peek, whitespace-normalised (mutant c: `!= 0` -> `> 0` drops the
# unresolved -1 latch state and survived the per-variable regex).
PEEK_TEXT = '{ uint64_t m = 0; if (s_ijit_owner_runtime_state != 0) m |= NS_DOBS_IJIT; if (s_dobs_iwin[0] != 0 || s_dobs_iwin[1] != 0) m |= NS_DOBS_IWIN; if (s_rage128ps_producer_enabled != 0) m |= NS_DOBS_RAGE128PS; if (s_v0213_ata_request_state != 0) m |= NS_DOBS_V0213; if (s_post_mr_armed != 0) m |= NS_DOBS_POST_MR; if (jit_verify_enabled != 0) m |= NS_DOBS_JIT_VERIFY; if (ns_fl_fetch_on != 0) m |= NS_DOBS_FL_FETCH; if (ns_q7_on != 0) m |= NS_DOBS_Q7; if (!s_dobs_chain_log_checked || s_dobs_chain_log_enabled) m |= NS_DOBS_CHAIN_LOG; if (s_seed_count != 0) m |= NS_DOBS_SEED; if (s_dobs_snap[0] != 0 || s_dobs_snap[1] != 0) m |= NS_DOBS_SNAPSHOT; if (s_c5_fe06_helper_receipt.active || (s_fe06_segment_digest_enabled && s_fe06_segment_digest.active)) m |= NS_DOBS_FE06; if (s_vm_payload_outcome_enabled != 0) m |= NS_DOBS_PAYLOAD; if (s_m18_block_observers_state != 0) m |= NS_DOBS_BLOCK_OBS; if (g_pk_block_hook_state != 0) m |= NS_DOBS_PK; if (s_bombpc_state != 0) m |= NS_DOBS_BOMBPC; if (s_mixedmode_resume_pending) m |= NS_DOBS_MIXEDMODE; if (s_m18_xcur_join_armed != 0) m |= NS_DOBS_XCUR; if (s_probe68k_state != 0) m |= NS_DOBS_PROBE68K; if (s_nm_trace_state != 0) m |= NS_DOBS_NM_TRACE; if (s_2043_fetch_state < 0 || s_2043_fetch_state == 1) m |= NS_DOBS_F2043; if (s_jsrl_state != 0) m |= NS_DOBS_JSRL; if (s_fw_state != 0) m |= NS_DOBS_FW; if (s_dw_state != 0) m |= NS_DOBS_DW; if (s_vh_state != 0) m |= NS_DOBS_VH; if (s_vmcs_state != 0) m |= NS_DOBS_VMCS; if (s_boot_phase_68k_state != 0) m |= NS_DOBS_BOOT_PHASE; if (s_iring_enabled != 0) m |= NS_DOBS_IRING; if (s_m18_ata_accept_state != 0) m |= NS_DOBS_ATA_ACCEPT; if (s_runtime_pc_enabled_state != 0) m |= NS_DOBS_RUNTIME_PC; if (s_probe_count != 0) m |= NS_DOBS_PROBE_PC; if (wp4_ext_trial::active) m |= NS_DOBS_WP4_EXT; if (wp4_dec_frame::pending_boundary) m |= NS_DOBS_WP4_DEC_FRAME; if (wp4_program_witness::active) m |= NS_DOBS_WP4_PROGRAM; if (jit_profile_enabled) m |= NS_DOBS_JIT_PROFILE; if (ns_icount_verify()) m |= NS_DOBS_ICOUNT_VERIFY; if (s_guest_ticks_unseen && g_guest_ticks_instruction_r24 != 0 && !s_guest_ticks_route_abandoned) m |= NS_DOBS_GUEST_TICKS; if (s_dispatch_observe_forced) m |= NS_DOBS_FORCED; return m; }'

# The one strong arming definition (mutant d: an emptied body survived).
ARM_DEFINITION = ('extern "C" void ns_dispatch_observe_arm(uint64_t bits)\n{\n'
                  '\t__atomic_fetch_or(&g_dispatch_observe_mask, bits, __ATOMIC_SEQ_CST);\n}\n')


# #2951 re-review mutants: (a) initial mask 0, (b) settle's restore OR removed,
# (c) a stray write of the mask elsewhere, (d) a 32-bit site-1 read, (e) a new
# unmasked observer on the site-1 inline path.  Each pin below kills one.
MASK_DEFINITION = 'extern "C" volatile uint64_t g_dispatch_observe_mask = NS_DOBS_INITIAL;\n'
MASK_INITIAL = "NS_DOBS_INITIAL       = ~0ull,"
SETTLE_BODY = (
    "static uint64_t ns_dispatch_observe_settle(void)\n{\n"
    "\tconst uint64_t on = ns_dispatch_observe_peek();\n"
    "\t__atomic_fetch_and(&g_dispatch_observe_mask, on, __ATOMIC_SEQ_CST);\n"
    "\tconst uint64_t again = ns_dispatch_observe_peek();\n"
    "\tif (again & ~on)\n"
    "\t\t__atomic_fetch_or(&g_dispatch_observe_mask, again, __ATOMIC_SEQ_CST);\n"
    "\treturn again;\n}\n")
LOAD_DEFINITION = ("static inline uint64_t ns_dispatch_observe_load(void)\n{\n"
                   "\treturn __atomic_load_n(&g_dispatch_observe_mask, __ATOMIC_RELAXED);\n}\n")
# Every line in src that names the mask word, outside comments: the definition,
# the arm and settle writes, and the header's declaration and load.  Nothing
# else may read or write it.
MASK_MENTIONS = {
    "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp": [
        'extern "C" volatile uint64_t g_dispatch_observe_mask = NS_DOBS_INITIAL;',
        "__atomic_fetch_or(&g_dispatch_observe_mask, bits, __ATOMIC_SEQ_CST);",
        # #2927 C4 stage 2: read-only address export for the JIT's inline lookup
        "return &g_dispatch_observe_mask;",
        "__atomic_fetch_and(&g_dispatch_observe_mask, on, __ATOMIC_SEQ_CST);",
        "__atomic_fetch_or(&g_dispatch_observe_mask, again, __ATOMIC_SEQ_CST);",
    ],
    "include/ns_dispatch_observe.h": [
        'extern "C" volatile uint64_t g_dispatch_observe_mask;',
        "return __atomic_load_n(&g_dispatch_observe_mask, __ATOMIC_RELAXED);",
    ],
}
# Site 1 inline path (from its block-entry PC to pdi_jit_post, the three cold
# lambda bodies excluded), as for the fast edge: changing it is deliberate.
SITE1_INLINE_CALLS = [
    "ns_m18_vm_shadow_consume_jit_flush", "NS_PPC_LE_DIVERT", "ns_s1_fetch_phys_low", "ns_xlate_jit_fetch_class",
    "ns_dispatch_observe_load", "ns_m18_ijit_owner_armed", "force_exact",
    "ppc_jit_aarch64_xlate_lookup", "ppc_jit_aarch64_xlate_prepare",
    "ppc_jit_aarch64_lookup_fast",
    "ppc_jit_aarch64_ilk_verify_note",   # #3218 shadow verify grader, only while a prediction is pending
    "ppc_jit_aarch64_compile", "ns_fl_fetch_note",
    "ns_q7_pc_note", "ppc_jit_aarch64_xlate_done", "__attribute__", "__attribute__",
    "__attribute__", "ns_dispatch_observe_load", "ns_dispatch_observe_cold", "dobs_site1", "ns_m18_instruction_arena_pc",
    "ns_mrt_arena_resume", "ns_mrt_vec_dispatch", "ns_vm_selector_census_observe",
    "ns_progress_hwm_record", "ns_dr_r24_live", "ns_dr68k_first_check",
    "ns_nk_copy_entry_audit", "ppc_jit_invoke",
]


def calls_in(code, trivial=True):
    """Call names in source order; comments and string literals ignored."""
    names = [n for n, _ in sorted(LSM.find_calls(LSM.strip_noncode(code)), key=lambda t: t[1])]
    return names if trivial else [n for n in names if n not in TRIVIAL]


def block_after(text, start):
    """Text of the brace block that opens at or after `start`."""
    i = text.index("{", start)
    depth = 0
    for j in range(i, len(text)):
        if text[j] == "{":
            depth += 1
        elif text[j] == "}":
            depth -= 1
            if depth == 0:
                return text[i:j + 1]
    raise AssertionError("unbalanced block at %d" % start)


class DispatchObserveMaskSource(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cpu = CPU.read_text()
        cls.code = LSM.strip_comments(cls.cpu)
        cls.header = HEADER.read_text()
        cls.lambdas = {}
        for name in ("dobs_site1", "dobs_site2", "dobs_verify_post"):
            at = cls.code.find("auto %s = [" % name)
            if at < 0:
                raise AssertionError("could not find code under test: cold lambda %s" % name)
            cls.lambdas[name] = block_after(cls.code, at)
        b = cls.code.index("\nvoid powerpc_cpu::execute(uint32 entry)")
        p = cls.code.index("static uint64_t ns_dispatch_observe_peek(void)")
        cls.peek = block_after(cls.code, p)
        del b
        # inline fast edge: from the site-2 head to its inline block call
        h = cls.code.index("jit_block_start_pc = pc();\n", cls.code.index("auto dobs_verify_post = ["))
        e = cls.code.index("goto pdi_jit_post;", cls.code.index("} else if (fn) {", h))
        cls.fast_edge = cls.code[h:e]
        s1 = cls.code.index("if (dobs_site1(")
        s1h = cls.code.index("if (fn) {", s1)
        cls.site1_hot = cls.code[s1h:cls.code.index("pdi_jit_post:", s1h)]
        cls.site2_hot = cls.code[cls.code.index("} else if (fn) {", h):e]

    def bits(self):
        return set(re.findall(r"NS_DOBS_([A-Z0-9_]+)\s*=\s*1ull", self.header))

    def test_every_cold_call_is_mapped(self):
        known = set(OBSERVER_CALLS) | BLOCK_OBS_BANK | set(DEFAULT_ON_CALLS) | HELPERS
        for name, body in self.lambdas.items():
            unknown = sorted(set(calls_in(body)) - known)
            self.assertEqual(unknown, [], "%s calls %s: a new observer needs a mask bit "
                             "(OBSERVER_CALLS + ns_dispatch_observe.h + peek + arming)" % (name, unknown))

    def test_every_bit_has_enum_and_peek(self):
        used = set(OBSERVER_CALLS.values()) | set(OBSERVER_TOKENS.values()) | {"BLOCK_OBS", "IJIT"}
        self.assertTrue(used <= self.bits(), sorted(used - self.bits()))
        for bit in self.bits():
            self.assertIn("NS_DOBS_%s;" % bit, self.peek, "peek has no 'could act' read for %s" % bit)

    def test_peek_reads_state_only(self):
        # A gate *function* in the peek could resolve a latch earlier than the
        # original code did; only these pure reads are allowed.
        allowed = {"ns_icount_verify"}
        self.assertEqual(sorted(set(calls_in(self.peek)) - allowed), [])
        for bit, (var, _) in STATE.items():
            self.assertRegex(self.peek, r"\b%s\b[^;]*NS_DOBS_%s;" % (re.escape(var), bit))

    def test_state_writes_arm_their_bit(self):
        names = re.compile("|".join(re.escape(v) for v, _ in STATE.values()))
        files = write_files()
        self.assertGreater(len(files), 200, "source walk found too few files")
        for path in files:
            raw = path.read_text(errors="replace")
            if not names.search(raw):
                continue
            rel = str(path.relative_to(SRC))
            # A variable ppc-cpu.cpp declares `static` at file scope is its own
            # object; a same-named static elsewhere (ppc-jit.cpp has its own
            # jit_profile_enabled) is a different variable.
            local_only = {v for v, _ in STATE.values()
                          if re.search(r"(?m)^static\s[^;(]*\b%s\b" % re.escape(v), self.cpu)}
            code = LSM.strip_noncode(raw)
            try:
                _, scopes = LSM.parse_scopes(code)
            except LSM.SourceModelError:
                scopes = []   # unparseable: no latch exemption, every write must arm
            funcs = sorted((s for s in scopes if s.kind == "function"), key=lambda s: s.start)
            lines = code.split("\n")
            for bit, (var, latches) in STATE.items():
                if var in local_only and path.resolve() != CPU.resolve():
                    continue
                for m in re.finditer(r"(?<![\w.>])%s\s*=(?!=)\s*([^;]*);" % re.escape(var), code):
                    rhs = m.group(1).strip()
                    if rhs in ("0", "false", "0u", "NULL"):
                        continue   # a disarm can only make the mask conservative
                    head = code[max(0, m.start() - 80):m.start()]
                    if re.search(r"\b(static|extern|int|bool|uint32_t)\s*(\w+\s+)*$", head.split("\n")[-1]):
                        continue   # the declaration / initial value
                    fn = LSM.enclosing_function(funcs, m.start())
                    fname = fn.name.split("::")[-1] if fn else None
                    if fname in latches:
                        continue
                    if fname == "execute" and bit in EXECUTE_LATCHED:
                        continue
                    ln = code.count("\n", 0, m.start())
                    window = "\n".join(lines[ln:ln + ARM_WINDOW])
                    self.assertIn("ns_dispatch_observe_arm(NS_DOBS_%s)" % bit, window,
                                  "%s:%d writes %s outside its latch without arming NS_DOBS_%s"
                                  % (rel, ln + 1, var, bit))

    def test_named_arm_sites(self):
        for bit, sites in ARM_SITES.items():
            for rel, anchor in sites:
                code = (SRC / rel).read_text()
                i = code.find(anchor)
                self.assertGreaterEqual(i, 0, "could not find code under test: %r" % anchor)
                window = "\n".join(code[i:].split("\n")[:ARM_WINDOW + 1])
                self.assertIn("ns_dispatch_observe_arm(NS_DOBS_%s)" % bit, window,
                              "%s arming site %r does not set its bit" % (rel, anchor))

    def test_inline_paths_carry_no_observer(self):
        observers = set(OBSERVER_CALLS) | BLOCK_OBS_BANK
        for label, seg in (("site 1 inline", self.site1_hot), ("site 2 inline", self.site2_hot)):
            self.assertEqual(sorted(set(calls_in(seg)) & observers), [], label)
            for tok in OBSERVER_TOKENS:
                self.assertNotRegex(seg, r"\b%s\b" % re.escape(tok), "%s tests %s" % (label, tok))

    def test_default_on_items_match_cold_copies(self):
        for hot, cold in ((self.site1_hot, self.lambdas["dobs_site1"]),
                          (self.site2_hot, self.lambdas["dobs_site2"])):
            hot_seq = [c for c in calls_in(hot) if c in DEFAULT_ON_CALLS]
            cold_seq = [c for c in calls_in(cold) if c in DEFAULT_ON_CALLS]
            self.assertEqual(hot_seq, DEFAULT_ON_CALLS)
            self.assertEqual(cold_seq, DEFAULT_ON_CALLS)
            for anchor in ("ns_vm_selector_census_observe(", "ns_progress_hwm_record(",
                           "ns_dr68k_first_check(", "ns_nk_copy_entry_audit(",
                           "ns_mrt_arena_resume(", "ns_mrt_vec_dispatch(",
                           "ns_m18_instruction_arena_pc(jit_block_start_pc)",
                           "jit_block_start_pc == 0x500f4e40u", "!s_dr68k_first_seen"):
                line = lambda s: s[s.rindex("\n", 0, s.index(anchor)):s.index("\n", s.index(anchor))].strip()
                self.assertEqual(line(hot), line(cold), anchor)

    def test_fast_edge_inline_statement_list(self):
        self.assertEqual(calls_in(self.fast_edge, trivial=False), FAST_EDGE_INLINE_CALLS)
        self.assertEqual(self.fast_edge.count("ns_dispatch_observe_load()"), 2)

    def test_cold_paths_are_out_of_line(self):
        for name in self.lambdas:
            decl = self.cpu[self.cpu.index("auto %s = [" % name):]
            decl = decl[:decl.index("{")]
            self.assertIn("__attribute__((noinline, cold))", decl, name)

    def test_cold_order_pinned(self):
        # Original (pre-C1) order of the gated observers and default-on items,
        # verified once against origin/main 04d83d0c2 when this was written.
        s1 = [c for c in calls_in(self.lambdas["dobs_site1"])
              if c in OBSERVER_CALLS or c in DEFAULT_ON_CALLS]
        self.assertEqual(s1[:8], ["ns_iwindow_armed", "ns_iwindow_force_interp",
                                  "ns_rage128ps_producer_force_interp", "v0213_ata_request_armed",
                                  "v0213_ata_request_block_has_target", "ns_post_mr_enabled",
                                  "ns_post_mr_block_needs_exact", "ns_m18_instruction_arena_pc"])
        i = s1.index
        self.assertLess(i("ns_post_mr_boundary"), i("ns_vm_selector_census_observe"))
        self.assertLess(i("ns_vm_selector_census_observe"), i("ns_fe06_symmetric_poll"))
        self.assertLess(i("ns_m18_block_observers_armed"), i("ns_progress_hwm_record"))
        self.assertLess(i("ns_progress_hwm_record"), i("PkBlockHook"))
        self.assertLess(i("ns_m18_xcur_first_68k_join"), i("ns_dr68k_first_check"))
        self.assertLess(i("ns_dr68k_first_check"), i("probe68k_check"))
        self.assertLess(i("ns_runtime_pc_observe"), i("ns_nk_copy_entry_audit"))
        self.assertLess(i("ns_nk_copy_entry_audit"), i("ns_wp4_ext_observe_native"))

    def test_cold_call_lists_pinned(self):
        keep = set(OBSERVER_CALLS) | BLOCK_OBS_BANK | set(DEFAULT_ON_CALLS)
        for name, want in (("dobs_site1", COLD_SITE1_CALLS), ("dobs_site2", COLD_SITE2_CALLS)):
            got = [c for c in calls_in(self.lambdas[name]) if c in keep]
            self.assertEqual(got, want, "%s observer call list changed" % name)

    def test_peek_text_pinned(self):
        self.assertEqual(re.sub(r"\s+", " ", self.peek), PEEK_TEXT)

    def test_arm_definition_pinned(self):
        self.assertEqual(self.cpu.count(ARM_DEFINITION), 1)
        self.assertEqual(self.cpu.count("void ns_dispatch_observe_arm(uint64_t bits)\n{"), 1)

    def test_mask_definition_and_settle_pinned(self):
        self.assertEqual(self.cpu.count(MASK_DEFINITION), 1)
        self.assertEqual(self.header.count(MASK_INITIAL), 1)
        self.assertEqual(self.cpu.count(SETTLE_BODY), 1)
        self.assertEqual(self.header.count(LOAD_DEFINITION), 1)

    def test_mask_written_only_in_arm_and_settle(self):
        found = {}
        for path in write_files():
            raw = path.read_text(errors="replace")
            if "g_dispatch_observe_mask" not in raw:
                continue
            for line in LSM.strip_comments(raw).split("\n"):
                if "g_dispatch_observe_mask" in line:
                    found.setdefault(str(path.relative_to(SRC)), []).append(line.strip())
        self.assertEqual(found, MASK_MENTIONS)

    def test_mask_reads_are_full_width(self):
        self.assertIn("\t\t\t\tuint64_t dobs = ns_dispatch_observe_load();\n", self.cpu)
        for m in re.finditer(r"\bdobs\s*=(?!=)[^;]*;", self.code):
            self.assertEqual(m.group(0), "dobs = ns_dispatch_observe_load();")
        self.assertNotRegex(self.code, r"\b(?:uint32|uint32_t|uint16_t|uint8_t|int|unsigned|bool)\s+dobs\b")

    def test_site1_inline_calls_pinned(self):
        a = self.code.index("uint32 jit_block_start_pc = pc();")
        b = self.code.index("pdi_jit_post:", a)
        seg = self.code[a:b]
        for name in ("dobs_site1", "dobs_site2", "dobs_verify_post"):
            body = self.lambdas[name]
            i = seg.index(body)
            seg = seg[:i] + seg[i + len(body):]
        self.assertEqual(calls_in(seg, trivial=False), SITE1_INLINE_CALLS)

    # #2927 C4 step 3a: the route bit.  (a) every dispatcher mask test goes through the
    # predicate, (b) the predicate keeps ONLY the ticks bit hot and only while the peek would
    # keep it (a stale bit must go cold so settle clears it, else the jump cache stays off),
    # (c) the latch releases the bit through settle, never a direct write.
    PREDICATE_BODY = (
        "static inline __attribute__((always_inline)) bool ns_dispatch_observe_cold(uint64_t dobs)\n{\n"
        "\treturn __builtin_expect(dobs != 0, false) &&\n"
        "\t       !(dobs == NS_DOBS_GUEST_TICKS && s_guest_ticks_unseen && g_guest_ticks_instruction_r24 != 0 &&\n"
        "\t         !s_guest_ticks_route_abandoned);\n}\n")

    def test_guest_ticks_route_bit(self):
        self.assertEqual(self.cpu.count(self.PREDICATE_BODY), 1)
        # (d, follow-up) the decision is taken once per dispatch and reused after the block: the
        # latch flips the predicate's input inside the dispatch where it fires
        self.assertEqual(self.code.count("dobs_cold = ns_dispatch_observe_cold(dobs);"), 2)
        self.assertEqual(len(re.findall(r"if \(dobs_cold\)", self.code)), 3)
        self.assertNotIn("if (ns_dispatch_observe_cold(", self.code)
        # (e, follow-up) the route bound releases the bit through settle too, after its state write
        chk = block_after(self.code, self.code.index("ns_guest_ticks_route_check(unsigned long long c)\n{") - 1)
        self.assertLess(chk.index("s_guest_ticks_route_abandoned = true;"), chk.index("ns_dispatch_observe_settle()"))
        self.assertNotRegex(self.code, r"__builtin_expect\(dobs != 0, false\)\)")
        fire = self.code[self.code.index("void ns_guest_ticks_fire(uint32_t r24, uint32_t bpc)\n{"):]
        fire = block_after(fire, 0)
        self.assertIn("s_guest_ticks_unseen = false;", fire)
        self.assertIn("ns_dispatch_observe_settle()", fire)
        self.assertLess(fire.index("s_guest_ticks_unseen = false;"), fire.index("ns_dispatch_observe_settle()"),
                        "settle before the latch state write would keep the bit")
        # (f, #3003 review) the producer-reached receipt must not contain the tick thread's claim
        # text (grep OWNER=guest must match only the claim) and must name a post-bound fire
        fmt = self.cpu[self.cpu.index('"[GUEST-CLOCK] producer-reached '):]
        fmt = fmt[:fmt.index(");")]
        self.assertNotIn("OWNER=", fmt)
        self.assertIn('"abandoned-earlier"', fmt)
        rec = block_after(self.code, self.code.index("ns_guest_ticks_record(uint32_t r24, uint32_t bpc) {") - 1)
        self.assertIn("ns_guest_ticks_fire(r24, bpc);", rec)

    def test_guest_ticks_runner_pins_also_run_in_ci(self):
        # #3003 review: these were pinned only by jit-test/run-guest-clock-latch.py, which runs
        # under `make test-jit`, not in CI.  Source pins only: the fixture's behaviour (the
        # WARN lines a run prints, the post-bound receipt it emits) still needs that runner.
        # What this does NOT establish: that the dispatcher reaches these calls at run time.
        rp = LSM.strip_comments((SRC / "rom_patches.cpp").read_text())
        # (a) every non-zero producer write is the publication helper's, which arms the bit
        # next, and both PatchROM paths publish through it
        pubs = [m for m in re.finditer(r"\bg_guest_ticks_instruction_r24\s*=(?!=)\s*([^;]*);", rp)
                if m.group(1).strip() not in ("0", "0u")]
        self.assertEqual([m.group(1).strip() for m in pubs], ["r24"], "one write, inside the helper")
        helper = block_after(rp, rp.index("void ns_publish_guest_ticks_producer(uint32 r24)"))
        self.assertIn("ns_dispatch_observe_arm(NS_DOBS_GUEST_TICKS);",
                      helper.split("g_guest_ticks_instruction_r24 = r24;", 1)[1])
        self.assertEqual(rp.count("ns_publish_guest_ticks_producer("), 3,
                         "helper definition + the two PatchROM publications")
        # (b) the dispatcher runs the bound check and the READY WARN
        self.assertIn("(void)ns_guest_ticks_route_check(jit_block_count);", self.code)
        self.assertIn('ns_guest_ticks_unfired_warn("ready", jit_block_count);', self.code)
        # (c) the exit WARN (review G1/G2): registered once by the bound check, and it prints
        # only for a published producer whose latch never fired
        chk = block_after(self.code, self.code.index("ns_guest_ticks_route_check(unsigned long long c)\n{") - 1)
        self.assertIn("atexit(ns_guest_ticks_exit_report);", chk)
        self.assertLess(chk.index("atexit(ns_guest_ticks_exit_report);"), chk.index("c < NS_GUEST_TICKS_ROUTE_BOUND"),
                        "the exit report must be registered before the bound test returns early")
        rep = block_after(self.code, self.code.index("static void ns_guest_ticks_exit_report(void)"))
        self.assertRegex(rep, r"if \(s_guest_ticks_unseen && g_guest_ticks_instruction_r24 != 0\)\s*"
                              r'ns_guest_ticks_unfired_warn\("exit", ')
        # (d) the bound: 100M C dispatches, then abandon, settle, and say so
        self.assertRegex(self.code, r"#define NS_GUEST_TICKS_ROUTE_BOUND 100000000ull\b")
        self.assertLess(chk.index("ns_dispatch_observe_settle()"),
                        chk.index('ns_guest_ticks_unfired_warn("route-abandoned", c);'))
        # (e) the WARN text a reader greps for, with its three route-bit states
        warn = block_after(self.code, self.code.index("void ns_guest_ticks_unfired_warn(const char *when"))
        self.assertIn('"[GUEST-CLOCK] WARN latch-unfired when=%s ', warn)
        for state in ('"abandoned"', '"held"', '"clear"'):
            self.assertIn(state, warn)

    # #2927 C4 stage 4 (RAM-target jump cache): a second inline dispatch path that skips the C
    # fast edge for IR=1 RAM targets.  FAST_EDGE_INLINE_CALLS above is unchanged (the dispatcher
    # itself did not change); what is added is the obligation risk 2 names: the RAM stub's design
    # comment in ppc-jit.cpp must account for EVERY fast-edge statement it skips, so a statement
    # added to the fast edge later fails here until someone has decided whether a RAM hit may skip
    # it.  It also pins that the stub reads the full observer mask word at run time (the one
    # condition that keeps every default-off observer seeing every RAM dispatch) and tests the
    # flags word with every bit but JIT_EXEC_RETURN (the deferred-flush wake bit included).
    # What this does NOT establish: that the comment's reasoning is right (review), or that the
    # stub behaves as written (jit-test/run-indirect-lookup.py's ram-target cases and mutants).
    def test_ram_target_stub_accounts_for_the_fast_edge(self):
        jit = (SRC / "kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp").read_text()
        start = jit.index("/* ---- #2927 C4 stage 4: TAKEN bclr to IR=1 RAM targets under Coherent Memory")
        skips = jit[jit.index("WHAT A HIT SKIPS", start):jit.index("WHAT THIS DOES NOT ESTABLISH", start)]
        missing = sorted({c for c in FAST_EDGE_INLINE_CALLS if not re.search(r"\b%s\b" % re.escape(c), skips)})
        self.assertEqual(missing, [], "the RAM stub's skip list does not account for %s" % missing)
        stub = jit[jit.index("static void emit_ilk_ram_stub(void)\n{"):]
        stub = stub[:stub.index("\n}\n")]
        self.assertIn("emit_load_global64(RTMP0, (const void *)ns_dispatch_observe_mask_addr());", stub)
        self.assertIn("emit32(0xF9400000u | ((uint32_t)(pgoff >> 3) << 10) | ((uint32_t)rd << 5) | (uint32_t)rd);",
                      stub, "the ADRP+LDR mask load must stay 64-bit")
        self.assertIn("emit32(0xF9400000u | ((uint32_t)rd << 5) | (uint32_t)rd);",
                      stub, "the imm64 fallback mask load must stay 64-bit")
        self.assertIn("emit_and_imm32(RTMP0, RTMP0, ~JIT_SPCFLAG_JIT_EXEC_RETURN, RTMP3);", stub)

    # #3218 (RAM jump cache stage 2): the stub's IR=0 arm is a third inline path past the fast edge,
    # for NanoKernel-style IR=0 RAM targets.  FAST_EDGE_INLINE_CALLS and DEFAULT_ON_CALLS are
    # unchanged (the dispatcher did not change).  The obligation is the same as stage 1's: the IR=0
    # skip list must name every fast-edge statement, so one added later fails here until someone has
    # decided whether an IR=0 hit may skip it.  It also pins the arm's two own refusals in the
    # emitter (LOW_END, the RAM range read now; the always-zero custody latch was retired in #3380)
    # and that the arm reuses the shared front checks.  What this does NOT establish: that the
    # reasoning is right (review) or that the arm behaves as written (run-indirect-lookup.py's ir0
    # cases and mutants).
    def test_ram_target_ir0_arm_accounts_for_the_fast_edge(self):
        jit = (SRC / "kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp").read_text()
        start = jit.index("/* ---- #2927 C4 stage 4: TAKEN bclr to IR=1 RAM targets under Coherent Memory")
        skips = jit[jit.index("WHAT AN IR=0 HIT SKIPS", start):jit.index("WHAT THIS DOES NOT ESTABLISH", start)]
        missing = sorted({c for c in FAST_EDGE_INLINE_CALLS + DEFAULT_ON_CALLS
                          if not re.search(r"\b%s\b" % re.escape(c), skips)})
        self.assertEqual(missing, [], "the IR=0 arm's skip list does not account for %s" % missing)
        stub = jit[jit.index("static void emit_ilk_ram_stub(void)\n{"):]
        stub = stub[:stub.index("\n}\n")]
        arm = stub[stub.index("if (ir0) {\n\t\tir0_arm = jit_code_ptr;"):]
        for needle in ("s1::LOW_END >> 12",
                       "JIT_ILK_RAM_MISS_IR0_LOW", "&RAMBase", "&RAMSize", "JIT_ILK_RAM_MISS_IR0_RANGE",
                       "emit_front_and_hit(JIT_ILK_RAM_MISS_IR0_FRONT_EMPTY"):
            self.assertIn(needle, arm)
        self.assertNotIn("ns_vector_custody_latched", arm)
        # the arm sits after the shared mask and flags tests, so the observer contract is stage 1's
        self.assertLess(stub.index("ns_dispatch_observe_mask_addr()"), stub.index("if (ir0) {\n\t\tir0_arm"))

    def test_forced_switch_is_catalogued(self):
        self.assertIn('getenv("NS_DISPATCH_OBSERVE_FORCE")', self.cpu)
        self.assertIn("if (s_dispatch_observe_forced) m |= NS_DOBS_FORCED;", self.cpu)


if __name__ == "__main__":
    unittest.main()
