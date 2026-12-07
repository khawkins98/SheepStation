# #974 exact matched Mac OS 9.1 / NanoKernel v02.21 lifecycle target.
INHERIT=newworld-e2e
PREFS=SheepShaver/tools/prefs-templates/newworld-e2e-v0221.prefs

# The exact-family interrupt reconstruction, as carried by the sibling newworld-e2e-v0213 and by
# this pair's own heavy-ata-aim-addbus-v0221-91. This profile shipped with NO ENV line, so it
# inherited only the parent's clock trace and ran the older ROM without the reconstruction:
# measured 2026-08-23, it reached program_max=8 and DR68K but emitted no ATA-ACCEPT/boot-vcb
# marker at all and never loaded the System. The parent's synthetic host IRQ source has no
# QEMU/hardware producer here, and an un-EOIed priority-8 edge masks the real priority-2 ATA
# interrupt -- which is exactly the observed shape -- so NS_NW_HOST_IRQ=0 belongs with the rest.
#
# Since #988/PR #991 these gates also carry the display driver-ist route, without which the NDRV
# opens complete-no-interrupts and the cursor never receives its JCrsrTask cadence. So the
# missing ENV would have cost the pointer even on a run that did reach Finder.
ENV='NS_M18_V0213_INTERRUPT_ATTACH=1 NS_M18_V0213_INTERRUPT_HELPER=1 NS_M18_V0213_INTERRUPT_CLOSURE=1 NS_M18_V0213_PPC_LOWMEM_ALIAS=1 NS_NW_HOST_IRQ=0 NS_GUEST_CLOCK_TRACE=1'
LABEL='newworld-e2e-v0221'
ASSETS='rom-newworld-91-v0221 iso-91'
ATA_IMAGE=disk-ata-91
EXPECT='[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan 88/88, writes=1812, runtime publications=9, legacy-mutators=skipped, identity=e20aa0d0, adb=502fd750/5000a512, ticks-r24=5000c7a2, exc=1:503150c4-503150e0/503228ac-503228f0, sony=00000000;;[SYSV] osVersion=0x0910;;[READY] desktop settled;;[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.;;[DUMP-DONE] atexit dumps complete'
