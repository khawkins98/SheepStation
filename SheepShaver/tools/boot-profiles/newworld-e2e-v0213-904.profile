# #974 lifecycle target for the MATCHED Mac OS 9.0.4 / NanoKernel v02.13 pair.
#
# The sibling newworld-e2e-v0213 profile is NOT this pair: it runs the v02.13 ROM against the
# 9.2.1 System, a portability witness for a pairing no user-owned media can produce. This one
# takes both halves from the same 9.0.4 medium, which is what a real NewWorld Mac does (it
# loads its Mac OS ROM from the System Folder on its boot volume).
#
# WHY IT EXISTS: heavy-ata-aim-addbus-v0213-904 already states what a 9.0.4 BOOT looks like,
# but its EXPECT stops at [READY]. The #974 promotion criterion is the full lifecycle --
# settled Finder, host input capture/release, authentic Cuda POWERDOWN -- which is what
# run_newworld.py drives and what this profile's EXPECT states. Until this existed there was
# no way to express a 9.0.4 lifecycle pass at all.
#
# GUARD: this is a research witness, not a support claim. A pass here is a precondition for
# promoting v02.13, never the promotion itself (see #974's support-claim criterion).
INHERIT=newworld-e2e
PREFS=SheepShaver/tools/prefs-templates/newworld-v0213-904.prefs

# The exact-family interrupt reconstruction, as in the sibling v0213 profiles. v02.13 predates
# the later DriverServices fallback that attaches interrupt properties after MotherBoardHAL's
# one-shot scan. Since #988/PR #991 that reconstruction also carries the display route, without
# which the NDRV opens complete-no-interrupts and the cursor never receives its cadence.
# The parent's synthetic host IRQ source stays disabled: it has no QEMU/hardware producer, and
# an un-EOIed priority-8 edge masks the real priority-2 ATA interrupt.
ENV='NS_M18_V0213_EXPERIMENTAL=1 NS_M18_V0213_INTERRUPT_ATTACH=1 NS_M18_V0213_INTERRUPT_HELPER=1 NS_M18_V0213_INTERRUPT_CLOSURE=1 NS_M18_V0213_PPC_LOWMEM_ALIAS=1 NS_NW_HOST_IRQ=0 NS_GUEST_CLOCK_TRACE=1'
LABEL='newworld-e2e-v0213-904'

# `trampoline-elf` is deliberately ABSENT, as in every v0213 profile: listing it points
# NS_M18_ASSET at the staged 9.0.1 MacOS.elf, which the admitted v02.13 ROM correctly rejects
# ([S2B-ASSET-MISMATCH]). Omitting it lets the emulator extract the Trampoline the matched ROM
# itself carries (#357, [S2B-ASSET-FROM-ROM]) -- the only correct source for a matched pair.
ASSETS='rom-newworld-904-v0213 iso-904'
ATA_IMAGE=disk-ata-904

# The cutover record is a property of the ROM, so it matches the sibling v0213 profile exactly;
# the System-dependent half is [SYSV] osVersion=0x0904. The remaining markers are the parent's
# lifecycle contract, restated in full because the format has no per-key override.
EXPECT='[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan 88/88, writes=1824, runtime publications=9, legacy-mutators=skipped, identity=b8d0b672, adb=502fd750/50010b96, ticks-r24=500131a2, exc=1:50317f24-50317f40/5031f8a8-5031f8d4, sony=00000000;;[SYSV] osVersion=0x0904;;[READY] desktop settled;;[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.;;[DUMP-DONE] atexit dumps complete'
