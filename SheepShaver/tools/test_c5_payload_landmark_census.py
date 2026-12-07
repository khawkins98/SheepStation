#!/usr/bin/env python3
"""SOURCE-SHAPE (structural) guard: the C5 payload landmark census observer.

A green result certifies only that the census observer's seams, its 68k
signature windows and its UNMEASURED honesty strings are still present in
`ppc-cpu.cpp`. It does NOT certify that the observer runs, that any
landmark is ever fetched, or that a census printed at boot is correct --
only an armed boot with `NS_M18_C5_*` can say that. See `ns_source_shape`
and `docs/DIAGNOSTICS.md`, "Source-shape (structural) tests".
"""

from ns_source_shape import banner, load, passed

NAME = "c5 payload landmark census"
SOURCE = load("src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp")
banner(NAME, SOURCE)

observer = SOURCE.between("static void ns_c5_payload_landmark_ambient",
                          "static void ns_c5_return_ambient")
observer.require("s_c5_return_latch.stage != NS_C5_RETURN_TARGET_PENDING")
observer.require("s_c5_return_latch.owner(s_c5_return_generation")
observer.forbid("ns_boot3_tx_hash")
observer.forbid("NsC5PtchHandleExtent")
observer.forbid("ns_c5_return_refuse_owner")
observer.forbid(".refuse(")
observer.require("(uint64_t)pc + 8u > hi")

offsets = ("6bce", "6c14", "73e6", "741a", "741e",
           "75ca", "76b6", "76cc", "76ec")
windows = (
    "{0x3e00u,0x6600u,0x01c0u,0x49eeu}",
    "{0x7000u,0x302cu,0x0002u,0x7201u}",
    "{0x282eu,0x001cu,0x2a2eu,0x0018u}",
    "{0x6700u,0x0496u,0x21ccu,0x0b78u}",
    "{0x21ccu,0x0b78u,0x422cu,0x0101u}",
    "{0x2640u,0x200bu,0x504fu,0x6700u}",
    "{0x3c00u,0x504fu,0x6600u,0x01feu}",
    "{0x3c00u,0x504fu,0x6600u,0x01e8u}",
    "{0x4e90u,0x3c00u,0x584fu,0x600eu}",
)
for i, (offset, window) in enumerate(zip(offsets, windows)):
    observer.require_count(f"case 0x{offset}u: index = {i};", 1)
    observer.require_count(window, 1)
observer.require_count("{0x4000u,0x0160u,0x526cu,0x0048u}", 1)
observer.require("if (offset == 0x3b0eu)")
observer.require("ns_boot3_tx_words(pc, core[index], 4u)")
observer.require("core_signature_miss(s_c5_return_generation, index)")
observer.require("vbl_signature_miss(s_c5_return_generation)")

target = SOURCE.between("static void ns_c5_return_target_event",
                        "static bool ns_c5_return_revalidate")
target.require("s_c5_payload_landmarks.reset();")
target.require("s_c5_payload_landmarks.arm(s_c5_return_generation);")

# The census must keep saying UNMEASURED rather than printing a plausible zero:
# a forged zero here would read as "no landmarks fetched" (HOW-WE-WORK, "a zero
# proves nothing without a liveness witness").
SOURCE.require('"FETCHED-CANDIDATE-ONLY" : "UNMEASURED"')
SOURCE.require("provider_76ec=%s core_fetches=")
SOURCE.require('"FETCHED-COMPLETE" : "UNMEASURED"')
SOURCE.require("bitmap=UNMEASURED ordered_prefix=UNMEASURED")
SOURCE.require('fprintf(stderr, "UNMEASURED")')

observer.forbid("vm_write", "the census observer must stay read-only")
observer.forbid("vm_write_memory", "the census observer must stay read-only")

passed(NAME)
