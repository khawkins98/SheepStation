# WHAT: LIGHT NewWorld boot — same gate set as heavy-baseline but with NS_M18_HEAVY_68K=0,
#       so the 68k emulator is NOT dispatched into the live HEAVY arena. Use as the contingency
#       when the HEAVY 68k path is the suspect and you need a forge-style reference run.
# BUILD: same #37 NameRegistry-fix dependency as heavy-baseline.
# GUARD: LIGHT is the FORGE dead-end contingency — the M8->M17 forge arc was banked NO-GO
#        (see docs/dev/HANDOFF.md). Do NOT treat a LIGHT boot's progress as a HEAVY result; the two
#        diverge at the 68k dispatch. Confirm which world you are in before trusting dynamics.
ENV='NS_M18_MMCB_MAP=1 NS_DR_R24_RING=1 NS_M18_TRAMPOLINE=1 NS_M18_NK_SUPERVISOR=1 NS_M18_PAGED_MMU=1 NS_M18_LIVE_KDP=1 NS_M18_HEAVY_68K=0 NS_TERM_DUMP=1'
TIMEOUT=15
LABEL='light-contingency'

# ── Asset needs (#355; consumed by `sheep`, accepted-and-ignored by ss-slot-boot.sh) ─────
# Logical names from SheepShaver/tools/assets.toml. `sheep boot` preflights these BEFORE
# launching, so a missing asset fails in ~2s naming its remedy instead of failing mid-boot
# (`trampoline-elf` is optional validation/override; a wrong ROM is [S2B-ROM-MISMATCH]).
ASSETS='rom-newworld trampoline-elf iso-921'
