# #436 exact Mac OS 9.0.4-media / NanoKernel v02.13 portability witness.
INHERIT=newworld-e2e
PREFS=SheepShaver/tools/prefs-templates/newworld-v0213.prefs
# v02.13 predates the later DriverServices fallback that attaches interrupt
# properties after MotherBoardHAL's one-shot scan. Keep the exact-family
# reconstruction as one profile-owned contract, rather than requiring callers
# to remember five correlated gates. The parent profile's synthetic host source
# is deliberately disabled: it has no QEMU/hardware producer, and if its lone
# edge is IACKed without an EOI its priority-8 in-service state masks the real
# priority-2 ATA interrupt, manufacturing a disk stall before Mac OS can mount.
ENV='NS_M18_V0213_EXPERIMENTAL=1 NS_M18_V0213_INTERRUPT_ATTACH=1 NS_M18_V0213_INTERRUPT_HELPER=1 NS_M18_V0213_INTERRUPT_CLOSURE=1 NS_M18_V0213_PPC_LOWMEM_ALIAS=1 NS_NW_HOST_IRQ=0'
LABEL='newworld-e2e-v0213'
ASSETS='rom-newworld-904-v0213 iso-921'
EXPECT='[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan 88/88, writes=1824, runtime publications=9, legacy-mutators=skipped, identity=b8d0b672, adb=502fd750/50010b96, ticks-r24=500131a2, exc=1:50317f24-50317f40/5031f8a8-5031f8d4, sony=00000000;;[SYSV] osVersion=0x0921;;[READY] desktop settled;;[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.;;[DUMP-DONE] atexit dumps complete'
