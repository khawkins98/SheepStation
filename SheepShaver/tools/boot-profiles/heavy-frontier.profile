# heavy-frontier — THE CURRENT FRONTIER BOOT. This is the machine we are trying to make work.
#
# = heavy-baseline + the FOUR gates whose CLOSURE is proven (2026-07-14) + the PROMOTED
#   default-ON OFCI_ADB (s401, 2026-07-18). Together they CLEAR the 0x500047ae SysError
#   park AND the downstream 0x50009c9c Cuda-init wall, advancing the 68k into deep
#   System-RAM init.
#
#   BASELINE  68k spin PC = 0x500047b0   (the SysError self-loop = the park; still the CONTROL)
#   FRONTIER  no 68k spin PC  (a deep-MemMgr COMPUTE SPIN in System-RAM; hwm>=6000
#             (6110-7919 observed, climbs as the spin retires PCs), both the SysError park
#             0x500047b0 AND the Cuda-init wall 0x50009c9c are GONE)
#
# ★ OFCI_ADB (s399/s400/s401): default-ON for NewWorld. Publishing our via-cuda ADB node
#   feeds the HardwareInit ProductInfo-merge the ADB bus it probes for, so the board-config
#   transport byte $dd4 (68k low-mem 0xdd4) derives as Cuda 0x06 (was the "no ADB bus"
#   fallback 0x0a). StartBoot's predicate 0x50001132 then PASSES and runs the Cuda-driver
#   one-time init 0x50009bb0, advancing off the 0x50009c9c poll-wedge. Confirm the mechanism
#   with --env 'NS_M18_PAGED_READ=0xdd4:1 NS_PROBE_68K=0x50009bba:1' (expect $dd4=0xc301bf06,
#   probe 0x50009bba match=1). Force off with NS_M18_OFCI_ADB=0 (reverts to the Cuda wall).
#
# THE FOUR GATES — each one REMOVES a forgery of ours or supplies real backing. Nothing is faked:
#   NS_M18_DTBASE_PROPAGATE    back the guest's OWN 0x64000000 extent   (#215; unbacked -> SIGSEGV)
#   NS_M18_UNIVTABLE_PROPAGATE Hnfo+0x08 := the guest's REAL UniversalInfoTableBase (0x6403a868)
#   NS_M18_DEV_USB             model the USB controller, so ExtValid1 bit 58 can be honestly TRUE
#                              (graduated in #480; absent below, explicit =0 is the off arm)
#
# ★★ WHY THEY MUST BE TOGETHER — READ THIS BEFORE "SIMPLIFYING" THE LIST.
#    They are each other's PRECONDITIONS. Tested ALONE, every one reads as inert or HARMFUL:
#      former whole-record gate alone -> program_max=0  (historical: merge wrote through an unbacked ptr)
#      UNIVTABLE without DTBASE   -> program_max=0  (aims the merge at unbacked memory)
#      DEV_USB alone              -> inert          (the merge that reads it never runs)
#      DTBASE alone               -> inert          (nothing consumes the backing yet)
#    A SINGLE-GATE BISECT IS STRUCTURALLY BLIND TO THIS. Our 23-way POKE-BISECT was.
#    Full ladder + citations: docs/archive/2026-07/planning/newsheep/2026-07-14-DIVERGENCE-LADDER.md
#
# ⚠ HONEST STATUS: the 0x500047ae park was cleared by the four gates (MEASURED, mechanism
#   still not fully explained — [ExpandMem+0x294] is 0). The downstream 0x50009c9c Cuda-init
#   wall is now cleared by OFCI_ADB (s399 VALIDATED, s400/s401). The NEW frontier is a bounded
#   MemMgr-trap COMPUTE SPIN in System-RAM (milestone-5): still uncharacterized, not "ROOTED".
#   The four gates + OFCI_ADB ARE default-ON in code now (OFCI_ADB promoted s401; the four
#   USB has now graduated through its native HID live gate; the other historical selectors
#   retain their policy documented in GRADUATED-SELECTORS.md.

ENV='NS_M18_TRAMPOLINE=1 NS_M18_NK_SUPERVISOR=1 NS_M18_PAGED_MMU=1 NS_M18_LIVE_KDP=1 NS_NW_PIC=1 NS_NW_HOST_IRQ=1 NS_NW_IRQ_CONSUME=1 NS_M18_HEAVY_68K=1 NS_M18_DTBASE_PROPAGATE=1 NS_M18_UNIVTABLE_PROPAGATE=1'
TIMEOUT=55
LABEL='heavy-frontier'

# EXPECTED SIGNATURE (re-baselined 2026-07-18, s401 — OFCI_ADB default-ON clears the Cuda wall):
#   program_max=8   dr68k=1   SIGSEGV=0
#   NO 68k spin PC: the frontier now runs interp/iRAM (a deep-MemMgr compute spin in
#   System-RAM), so the [DR68K] `68kPC(r24)=` heartbeat does NOT fire for the park. Assert
#   instead on the PLUMBING-IMMUNE guest-progress high-water mark hwm (>=6000; 6110-7919
#   observed, was 3612 at the Cuda park) and the ABSENCE of the old DR-world spin heartbeats.
#   The park-classifier gate is `make frontier-check` (hwm>=6000 AND old parks absent).
# EXPECT below is grep -F (FIXED strings, ';;'-separated) — NOT regex. The historical
# 'program_max=8|[DR68K]...' used a literal '|' that never matched (a latent grep-F bug).
EXPECT='program_max=8;;[DR68K] first instruction'
# The old DR-world spin heartbeats MUST be gone (park cleared). REACHED proves the boot ran
# far enough for the heartbeat to have sampled, so the absence is a real measurement.
ABSENT='68kPC(r24)=500047b0;;68kPC(r24)=50009c9e;;68kPC(r24)=50009ca4'
REACHED='program_max=8'

# ── THE PROMOTION RULE (this is the point of this file) ───────────────────────────────────
# A gate does not get to sit default-OFF forever. Default-OFF is for DIAGNOSTIC, DESTRUCTIVE
# or UNPROVEN interventions only. Once a gate's CLOSURE is proven — its preconditions are ON,
# its consumer is identified and reached, and the boot signature IMPROVES — it is PROMOTED
# INTO THIS PROFILE, and this profile becomes the standard boot for all frontier work.
#
# Ladder of promotion:
#   1. default-OFF gate, no closure          -> experimental; measure it, don't trust it
#   2. closure proven, signature improves    -> PROMOTED INTO heavy-frontier (here)
#   3. + `make e2e` PASS + test-jit=100 both arms + a gate-off byte-identical A/B
#                                            -> promoted to a REAL DEFAULT in code; drop from here
#
# Corollary: heavy-frontier is the ONLY env string frontier work should type. If you find
# yourself hand-rolling a 12-flag command line, the profile is stale — FIX THE PROFILE.

# ── Asset needs (#355; consumed by `sheep`, accepted-and-ignored by ss-slot-boot.sh) ─────
# Logical names from SheepShaver/tools/assets.toml. `sheep boot` preflights these BEFORE
# launching, so a missing asset fails in ~2s naming its remedy instead of failing mid-boot
# (`trampoline-elf` is optional validation/override; a wrong ROM is [S2B-ROM-MISMATCH]).
ASSETS='rom-newworld trampoline-elf iso-921'
