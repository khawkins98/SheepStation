"""Coverage-complete architectural lint for the JIT observer fast path.

The NewWorld investigation accumulated many opt-in observers at both mirrored
JIT dispatch seams.  Their aggregate gate is intentionally hand-written so
each observer retains its own value parser.  This lint derives the guarded call
inventory from both dispatch seams and requires every callee to have a maintained
primary-gate mapping; a newly bracketed observer cannot silently remain dead.

Run: python3 -m unittest test_jit_observer_gate_consistency
"""

import re
import unittest
from pathlib import Path

from source_audit import SourceAuditCase, read_source


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp"
GLUE = ROOT / "src/kpx_cpu/sheepshaver_glue.cpp"

OBSERVER_PRIMARY_GATES = {
    "r24ring_record": {"NS_DR_R24_RING", "NS_DR_R24_STREAM", "NS_DR_R24_OPCODE_STREAM"},
    "ns_dr_r24_alloc_snapshot": {"NS_DR_R24_ALLOC_SNAPSHOT"},
    "ns_m18_nrkey_dump": {"NS_M18_NRKEY_DUMP"},
    "ns_m18_zonewalk_check": {"NS_M18_ZONEWALK_DUMP"},
    "ns_m18_allocreq_dump": {"NS_M18_ALLOCREQ_DUMP"},
    "ns_m18_emdn_dump": {"NS_M18_EMDN_DUMP"},
    "a7trace_record": {"NS_DR_A7_TRACE"},
    "reach_latch_record": {"NS_M18_REACH"},
    "ns_vm_postpublish_aline_context": {"NS_M18_VM_POSTPUBLISH_ALINE_CONTEXT"},
    "ns_vm_postpublish_continuation_tuple": {"NS_M18_VM_POSTPUBLISH_CONTINUATION_TUPLE"},
    "ns_vm_organic_gestalt": {"NS_M18_VM_ORGANIC_GESTALT"},
    "ns_m18_nr_dump": {"NS_M18_NR_DUMP"},
    "ns_m18_wildtrap": {"NS_M18_WILDTRAP"},
    "ns_m18_excentry": {"NS_M18_EXC_TRAP"},
    "ns_m18_nulltarget": {"NS_M18_NULLTARGET"},
    "ns_m18_ndrv_walk_trace": {"NS_M18_NDRV_TRACE"},
    "ns_m18_nr_trap": {"NS_M18_NR_TRAP"},
    "ns_m18_cfm_connect": {"NS_M18_CFM_CONNECT"},
    "ns_m18_cfm_canary": {"NS_M18_CFM_CANARY"},
    "ns_m18_cfm_canary2": {"NS_M18_CFM_CANARY2"},
    "ns_m18_cfm_canary3": {"NS_M18_CFM_CANARY3"},
    "ns_m18_cfm_canary4": {"NS_M18_CFM_CANARY4"},
    "ns_m18_nrlib_pef_finalize": {"NS_M18_NRLIB_PEF_FINALIZE"},
    "ns_m18_cfm_nrlib_byname": {"NS_M18_CFM_NRLIB_BYNAME"},
    "ns_m18_cfm_nrlib_pumptest": {"NS_M18_CFM_NRLIB_PUMPTEST"},
    "ns_m18_cfm_romlib_connect": {"NS_M18_CFM_ROMLIB_CONNECT"},
    "ns_m18_nr_usb_populate": {"NS_M18_NR_USB_POPULATE"},
    "ns_m18_gsl_census": {"NS_M18_GSL_CENSUS"},
    "ns_m18_shim_census": {"NS_M18_SHIM_CENSUS"},
    "ns_m18_driver_install_census": {"NS_M18_DRIVER_INSTALL_CENSUS"},
    "ns_m18_r100_ndrv_identity": {"NS_M18_R100_NDRV_IDENTITY"},
    "ns_m18_rage128ps_selected_sink": {"NS_M18_RAGE128PS_PRODUCER_TRACE"},
    "ns_m18_r100_pixmap_handoff": {"NS_M18_R100_PIXMAP_HANDOFF"},
    "ns_m18_r100_conversion_probe": {"NS_M18_R100_CONVERSION_PROBE"},
    "ns_m18_r100_copy_alias_probe": {"NS_M18_R100_COPY_ALIAS_PROBE"},
    "ns_m18_r100_blockmove_join": {"NS_M18_R100_BLOCKMOVE_JOIN"},
    "ns_m18_rage128_qd_copy": {"NS_M18_RAGE128_QD_COPY"},
    "ns_m18_r100_qd_copy_census": {"NS_M18_R100_QD_COPY_CENSUS"},
    # Relocation changes where this observer fires, not who arms it. Keep its
    # explicit owner here so a new dispatch call cannot be silently dead.
    "ns_m18_ati_mode_census": {
        "NS_M18_ATI_MODE_CENSUS",
        "NS_M18_ATI_RESOLUTION_CHAIN",
        "NS_M18_ATI_PUBLIC_DM_CENSUS",
    },
    "ns_m18_driver_match_census": {"NS_M18_DRIVER_MATCH_CENSUS"},
    "ns_m18_driver_irq_census": {"NS_M18_DRIVER_IRQ_CENSUS"},
    "ns_m18_mpp_consumer_trace": {"NS_M18_MPP_CONSUMER_TRACE"},
    "ns_m18_cfm_rootconnect": {"NS_M18_CFM_ROOTCONNECT"},
    "ns_m18_v0213_interrupt_attach_block": {"NS_M18_V0213_INTERRUPT_ATTACH"},
    "snap68k_check": {"NS_M18_SNAP68K"},
    "ns_m18_c5_fetch_check": {"NS_M18_C5_FETCH"},
    # Three independent primaries, all read in ns_m18_c5_ptch_check's own
    # first-call init: NS_M18_VM_ACTIVATION_LEDGER and
    # NS_M18_FIRST_INTERP_SHADOW_SCALAR_LOAD each set s_c5_ptch_state on their
    # own, so neither is a secondary refinement of NS_M18_C5_PTCH.
    "ns_m18_c5_ptch_check": {
        "NS_M18_C5_PTCH",
        "NS_M18_VM_ACTIVATION_LEDGER",
        "NS_M18_FIRST_INTERP_SHADOW_SCALAR_LOAD",
    },
    # #1151 Spike 8 / #1166 observers bracketed at both seams by 4919cd5ba.
    # Each gate below is the one its own callee parses; NS_M18_C5_RETURN_LATCH
    # is a second primary inside ns_m18_boot3_transaction_check (it sets
    # s_boot3_tx_enabled without NS_M18_BOOT3_TRANSACTION being set at all).
    "ns_m18_atrap_hist_check": {"NS_M18_ATRAP_HIST"},
    "ns_m18_boot3_tail_reach_check": {"NS_M18_BOOT3_TAIL_REACH"},
    "ns_m18_boot3_transaction_check": {
        "NS_M18_BOOT3_TRANSACTION",
        "NS_M18_C5_RETURN_LATCH",
    },
    "psc_record": {"NS_M18_POST_SWEEP_CALLER"},
    "sel12_record": {"NS_M18_SELECTOR12_NORMALIZE"},
    "ns_m18_vm_movem_frame_check": {"NS_M18_VM_MOVEM_FRAME"},
    "t68k_trace": {"NS_M18_TRACE_68K"},
    "ns_m18_accl_identity_check": {"NS_M18_ACCL_IDENTITY"},
    "ns_m18_nr_demand_check": {"NS_M18_NR_DEMAND"},
    "ns_m18_exit_shell_check": {"NS_M18_EXIT_TO_SHELL_TRACE"},
    "probe68k_state": {"NS_M18_PROBE68K_MEM"},
    "ns_bootstate_poll": {"NS_M18_BOOTSTATE"},
    "dtrace_block_entry_check": {"NS_M18_DECODE_TRACE", "NS_M18_STEP_TRACE"},
    "ns_m18_cfm_resolve_log": {"NS_M18_CFM_RESOLVE_LOG"},
}

# These options refine an observer only after its mapped primary has armed the
# callee.  They must not enter the aggregate and independently tax every block.
OBSERVER_SECONDARY_OPTIONS = {
    "NS_DR_R24_START_PC": "r24ring_record",
    "NS_DR_R24_START_BLOCK_PC": "r24ring_record",
    "NS_DR_R24_STREAM_MAX": "r24ring_record",
    "NS_M18_VM_POSTPUBLISH_R24": "r24ring_record",
    "NS_DR_A7_TRACE_SPONLY": "a7trace_record",
    "NS_PROBE_68K_ALLBANDS": "snap68k_check",
    "NS_M18_TRACE_68K_WATCH": "t68k_trace",
    "NS_M18_ACCL_NEED": "ns_m18_accl_identity_check",
    "NS_M18_CFM_CANARY3_BODY": "ns_m18_cfm_canary3",
    "NS_M18_CFM_CANARY4_INIT": "ns_m18_cfm_canary4",
    "NS_M18_CFM_CANARY4_OPTS": "ns_m18_cfm_canary4",
    "NS_M18_NRLIB_PEF_FINALIZE_SEAM": "ns_m18_nrlib_pef_finalize",
    "NS_M18_CFM_NRLIB_BYNAME_FLAGS": "ns_m18_cfm_nrlib_byname",
    "NS_M18_CFM_ROMLIB_CONNECT_FLAGS": "ns_m18_cfm_romlib_connect",
    "NS_M18_CFM_ROOTCONNECT_KIND": "ns_m18_cfm_rootconnect",
    "NS_M18_CFM_ROOTCONNECT_REQ": "ns_m18_cfm_rootconnect",
}

GUARD = "if (__builtin_expect(block_observers, false))"


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.DOTALL)
    return re.sub(r"//.*", "", text)


def guarded_call_bodies(source):
    """Return ordered outer-call lists for every exact block-observer guard."""
    bodies = []
    cursor = 0
    while True:
        guard = source.find(GUARD, cursor)
        if guard < 0:
            return bodies
        pos = guard + len(GUARD)
        while source[pos].isspace():
            pos += 1
        if source[pos] == "{":
            depth = 1
            end = pos + 1
            while depth:
                if source[end] == "{":
                    depth += 1
                elif source[end] == "}":
                    depth -= 1
                end += 1
            body = source[pos + 1:end - 1]
        else:
            end = source.index(";", pos) + 1
            body = source[pos:end]
        calls = []
        for statement in strip_comments(body).split(";"):
            statement = statement.strip()
            if not statement:
                continue
            match = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\s*\(.*\)$", statement, re.DOTALL)
            if not match:
                raise AssertionError(f"unparsed guarded observer statement: {statement!r}")
            calls.append(match.group(1))
        bodies.append(calls)
        cursor = end


class JitObserverGateConsistencyCase(SourceAuditCase):
    @classmethod
    def setUpClass(cls):
        cls.source = read_source(SOURCE, errors="replace")
        cls.glue = read_source(GLUE, errors="replace")

    def aggregate_gates(self):
        match = self.requireRegex(
            r"static const char \*const gates\[\] = \{(?P<body>.*?)\n\s*\};",
            self.source,
            re.DOTALL,
        )
        return set(re.findall(r'"(NS_[A-Z0-9_]+)"', match.group("body")))

    def test_every_guarded_call_has_a_primary_gate_and_both_seams_match(self):
        self.assertSourceCount(self.source, GUARD, 10)
        bodies = guarded_call_bodies(self.source)
        self.assertEqual(len(bodies), 10, "expected five observer guards at each seam")
        first = [call for body in bodies[:5] for call in body]
        second = [call for body in bodies[5:] for call in body]
        self.assertEqual(first, second, "the mirrored observer seams diverged")
        # The maintained map is the inventory; a second hand-written numeric
        # total went stale when #480 added observers even though the set checks
        # below already detect missing, extra, and duplicated calls.
        self.assertEqual(len(first), len(OBSERVER_PRIMARY_GATES))
        self.assertEqual(set(first), set(OBSERVER_PRIMARY_GATES))
        for call in OBSERVER_PRIMARY_GATES:
            self.assertEqual(first.count(call), 1, call)

    def test_aggregate_is_derived_union_of_callee_primary_map(self):
        mapped = set().union(*OBSERVER_PRIMARY_GATES.values())
        self.assertEqual(self.aggregate_gates(), mapped)

    def test_secondary_options_are_not_independent_armers(self):
        aggregate = self.aggregate_gates()
        all_source = self.source + self.glue
        for option, callee in OBSERVER_SECONDARY_OPTIONS.items():
            self.assertNotIn(option, aggregate)
            self.assertIn(callee, OBSERVER_PRIMARY_GATES)
            self.assertIn(f'"{option}"', all_source, option)

    def test_both_dispatch_seams_keep_functional_observables_outside(self):
        self.assertSourceCount(
            self.source,
            "const bool block_observers = ns_m18_block_observers_armed();",
            2,
        )
        seam = re.compile(
            r"if \(__builtin_expect\(block_observers, false\)\) \{"
            r".*?ns_m18_emdn_dump\(.*?\);\s*\}"
            r"\s*// \[PROGRESS-HWM\].*?ns_progress_hwm_record\(.*?\);"
            r"\s*if \(__builtin_expect\(block_observers, false\)\) \{"
            r".*?probe68k_state\(.*?\);\s*\}"
            r".*?ns_m18_xcur_first_68k_join\(.*?\);"
            r"\s*// NS_PROBE_68K:.*?probe68k_check\(.*?\);",
            re.DOTALL,
        )
        self.assertEqual(
            len(seam.findall(self.source)),
            2,
            "both dispatch seams must leave progress HWM and functional DR68K/handoff work hot",
        )
        for call in (
            "ns_bootstate_poll(ns_m18_zone_rdword);",
            "dtrace_block_entry_check((uint32)jit_block_start_pc);",
            "ns_m18_cfm_resolve_log(this, (uint32_t)jit_block_start_pc);",
        ):
            guarded = re.compile(
                r"if \(__builtin_expect\(block_observers, false\)\)\s*" + re.escape(call)
            )
            self.assertEqual(len(guarded.findall(self.source)), 2, call)

    def test_ring_off_path_preserves_record_sequence(self):
        armed_start = self.source.index("static void jit_ring_record_armed(")
        wrapper_start = self.source.index(
            "jit_ring_record(powerpc_registers *r, char type,", armed_start
        )
        emulop_start = self.source.index(
            'extern "C" void ppc_jit_ring_record_emulop', wrapper_start
        )
        armed = self.source[armed_start:wrapper_start]
        wrapper = self.source[wrapper_start:emulop_start]

        self.assertNotIn("g_ns_recno++", armed)
        self.assertLess(wrapper.index("g_ns_recno++"), wrapper.index("jit_ring != NULL"))
        self.assertSourceCount(self.source, "jit_ring_record_armed(", 2)

    def test_interp_ring_keeps_initialization_out_of_hot_wrapper(self):
        init_start = self.source.index("static __attribute__((noinline)) void iring_init_once(")
        wrapper_start = self.source.index(
            "static inline __attribute__((always_inline)) int iring_check_enabled(",
            init_start,
        )
        capture_start = self.source.index("// JIT-block-entry capture:", wrapper_start)
        init = self.source[init_start:wrapper_start]
        wrapper = self.source[wrapper_start:capture_start]

        self.assertIn('getenv("NS_INTERP_RING")', init)
        self.assertNotIn("getenv", wrapper)
        self.assertIn("iring_init_once();", wrapper)
        self.assertSourceCount(self.source, "iring_check_enabled()", 3)

    def test_xcur_trace_pairs_bounded_entries_without_guest_writes(self):
        execute = read_source(
            ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp", errors="replace"
        )
        start = execute.index("/* NS_M18_XCUR_TRACE: last-N slot-1")
        end = execute.index("static int k15 = -1", start)
        observer = execute[start:end]

        self.assertIn("#define NS_XT_N 8", execute)
        self.assertIn("r->mmcbfc = vm_read_memory_4(gpr(3) + 0xfc)", observer)
        self.assertIn("else if (slot == 0 && g_xt_pending)", observer)
        self.assertIn("r->ret_r24 = gpr(24);", observer)
        self.assertIn("r->paired = true;", observer)
        self.assertIn("r->ret_mmcbfc = vm_read_memory_4(r->r3 + 0xfc)", observer)
        self.assertIn("NSM18XcurFirst68kJoin", execute)
        self.assertIn("NSM18XcurFirst68kPending", execute)
        self.assertIn('getenv("NS_M18_XCUR_TRACE")', self.source)
        self.assertIn("[XCUR-FETCH-SUMMARY]", execute)
        self.assertIn("fetch_accounted == g_xt_paired", execute)
        self.assertIn("NS_XT_FETCH_IDENTITIES 8", execute)
        self.assertIn("g_xt_fetch_id_overflow++", execute)
        self.assertIn("FIRST68K INCOMPLETE", execute)
        self.assertIn("prefetch_r24=%08x", execute)
        self.assertIn("r->gpr[24] - 2u", self.source)
        self.assertIn("g_xt_fetch_superseded++", observer)
        self.assertIn("RETURN INCOMPLETE", execute)
        self.assertIn("gpr(3) <= 0x68ffff00u", observer)
        self.assertIn('getenv("NS_M18_XCUR_TRACE_AFTER")', observer)
        self.assertIn("if (g_xt_seen <= g_xt_after)", observer)
        skip_start = observer.index("if (g_xt_seen <= g_xt_after)")
        capture_start = observer.index("const uint32 lk =", skip_start)
        self.assertNotIn("vm_read_memory_4", observer[skip_start:capture_start])
        self.assertIn("config_error=%u", execute)
        self.assertIn("ns_xt_writer_begin()", observer)
        self.assertIn("ns_xt_writer_end();", observer)
        self.assertIn("&g_xt_frozen, true, __ATOMIC_RELEASE", execute)
        self.assertNotRegex(observer, r"\b(?:vm_write_memory_4|WriteMacInt(?:8|16|32))\s*\(")

    def test_firmware_handoff_precedes_engine_selection(self):
        marker = "/* The firmware handoff belongs to the first genuine DR dispatch"
        start = self.source.index(marker)
        end = self.source.index("ppc_jit_aarch64_lookup_fast", start)
        dispatch = self.source[start:end]
        seed = "ns_m18_seed_fw_handoff_block();"

        self.assertIn("!s_fw_handoff_done", dispatch)
        self.assertIn("ns_dr_r24_live(dispatch_pc)", dispatch)
        self.assertLess(dispatch.index(seed), dispatch.index("jit_runtime_enabled()"))
        self.assertEqual(self.source.count(seed), 1)


if __name__ == "__main__":
    unittest.main()
