#!/usr/bin/env python3
"""SOURCE-SHAPE (structural) guard: the C5 return-trajectory latch.

A green result certifies only that the latch's arming gates, pinned exact
size/hash constants and verdict strings are still present in
`ppc-cpu.cpp`. It does NOT certify that the latch ever arms, that a
trajectory is observed, or that any verdict it prints is right. See
`ns_source_shape` and `docs/DIAGNOSTICS.md`, "Source-shape (structural)
tests".
"""

from ns_source_shape import banner, load, passed

NAME = "c5 return trajectory latch"
SOURCE = load("src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp")
banner(NAME, SOURCE)

SOURCE.require('"NS_M18_C5_RETURN_LATCH"')
SOURCE.require("MachineProfileIsNewWorld()")
SOURCE.require("PagedMmuEnabled()")
SOURCE.require("RomCompatIsV0227()")
if SOURCE.count("ns_m18_boot3_transaction_check(regs_ptr()") < 4:
    raise AssertionError(
        "SOURCE-SHAPE: fewer than 4 boot3 transaction dispatch seams remain")
SOURCE.require("if (!dispatcher) { const uint32_t pc = r24 - 2u; "
               "ns_c5_return_ambient(r24);")
SOURCE.require("if (!s_boot3_tx_full) return;")

# The quiet owner path must run before the census-only dispatcher exit.
ambient = SOURCE.index("ns_c5_return_ambient(r24);")
quiet_dispatcher = SOURCE.index("if (!s_boot3_tx_full) return;", ambient)
assert ambient < quiet_dispatcher

SOURCE.require("s_c5_return_latch.arm(++s_c5_return_generation")
SOURCE.require("s_boot3_tx.c5_handle")
SOURCE.require("s_boot3_tx.c5_body")
SOURCE.require("NS_C5_RETURN_EXACT_SIZE = 31760u")
SOURCE.require("NS_C5_RETURN_EXACT_HASH = 0x60e49e8au")
SOURCE.require("if (advanced) ns_c5_return_target_event(raw_r24);")
SOURCE.require("s_c5_return_latch.payload_return")
SOURCE.require("s_c5_return_latch.helper_rts")
SOURCE.require("s_c5_return_latch.caller_cont")

owner = SOURCE.between("static bool ns_c5_return_arm_owner_tuple",
                       "static bool ns_candidate_loader_map_snapshot")
owner.forbid("vm_write", "latch ownership must stay read-only")
owner.forbid("vm_write_memory", "latch ownership must stay read-only")
owner.forbid("420u", "no selector can mint latch ownership")

SOURCE.require("trajectory_verdict=%s")
SOURCE.require("INCONCLUSIVE-PARTIAL")
SOURCE.require("body_relative_adjacent_dedup_raw_r24=")
SOURCE.forbid("body_relative_leaders=")

summary = SOURCE.between("static void ns_c5_return_latch_summary",
                         "static void ns_boot3_tx_summary")
summary.forbid("ns_c5_return_revalidate();",
               "the summary must not re-run validation while reporting")
summary.forbid("ns_c5_return_owner")
summary.forbid("ns_boot3_tx_be32")

SOURCE.require("authority_stage=%s")
SOURCE.require("candidate_stage=%s")

passed(NAME)
