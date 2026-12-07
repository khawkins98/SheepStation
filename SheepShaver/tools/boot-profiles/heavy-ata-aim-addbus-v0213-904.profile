# WHAT: #974 Stage A — the MATCHED Mac OS 9.0.4 / NanoKernel v02.13 pair, i.e. the exact
#       ROM+System pairing a real NewWorld Mac has (a NewWorld Mac takes its Mac OS ROM
#       from the System Folder on its boot volume). This is heavy-ata-aim-addbus-v0213 with
#       the System swapped: that profile runs the v02.13 ROM against the 9.2.1 System, a
#       pairing no user-owned media can produce, which is exactly what #436 closed on.
#       Everything else — the v02.13 87/87 identity-bound patch plan, the ATA/AIM/AddBus
#       gates, the timeout — is inherited unchanged so the ONLY variable versus #436's
#       measured trail is the OS.
#
# BUILD: needs #436's exact v02.13 admission (NS_M18_V0213_EXPERIMENTAL, default-off).
#
# GUARD: this is an EXPERIMENTAL, un-accepted pair. Before trusting any dynamic finding,
#        confirm the run cleared the pre-S2b abort (`grep 'EXC-NK] FATAL'` must be empty)
#        and reached the `PowerPC CPU emulator` banner. Both verdict-tree branches of #974
#        Stage A are acceptable outcomes; neither may be reported without timescale=1
#        controlled evidence.
INHERIT=heavy-ata-aim-addbus
PREFS=SheepShaver/tools/prefs-templates/newworld-v0213-904.prefs
ENV='NS_M18_V0213_EXPERIMENTAL=1 NS_M18_V0213_INTERRUPT_ATTACH=1 NS_M18_V0213_INTERRUPT_HELPER=1 NS_M18_V0213_INTERRUPT_CLOSURE=1 NS_M18_V0213_PPC_LOWMEM_ALIAS=1 NS_NW_HOST_IRQ=0 NS_GUEST_CLOCK_TRACE=1'
TIMEOUT=115
LABEL='heavy-ata-aim-addbus-v0213-904'

# The parent's ASSETS/ATA_IMAGE are both overridden: the medium is the 9.0.4 pair, not the
# 9.2.1 one. disk-ata-904 is iso-904 normalized by `sheep media wrap` (the raw .toast reports
# "profile-ready no"); it stays LOCKED like disk-ata-921 for the #317 $76 anti-copy gate.
#
# `trampoline-elf` is deliberately ABSENT (as it is in the sibling v0213 profile). Listing it
# makes `sheep boot` set NS_M18_ASSET to the staged 9.0.1 MacOS.elf, which the admitted v02.13
# ROM correctly rejects hard:
#   [S2B-ASSET-MISMATCH] MacOS.elf identity does not match the admitted ROM
#   Need: ROM-matched MacOS.elf (v02.13, 74552 bytes, FNV-1a-64 a1cdc1298d48e1c8)
# Omitting it lets the emulator extract the Trampoline the ROM itself carries (#357,
# [S2B-ASSET-FROM-ROM]) — which for a matched pair is the only correct source.
ASSETS='rom-newworld-904-v0213 iso-904'
ATA_IMAGE=disk-ata-904

# The System this pair actually carries. The parent's EXPECT asserts `[SYSV] osVersion=0x0921`
# because every profile above this one boots 9.2.x media; inheriting it would make this
# profile demand a System its own medium cannot produce. Since #974 the acceptance harness
# reads a profile's EXPECT to learn WHICH System a pass must show, so this line is also what
# makes a 9.0.4 pass expressible at all — a run of this profile is now judged against 9.0.4
# and a 9.2.1 `[SYSV]` under it is a failure. Restated in full (the format has no per-key
# override); the ATA acceptance markers are the parent's, unchanged.
#
# This states WHAT A PASS WOULD LOOK LIKE. It is not a claim that this pair passes: #974
# Stage A measured it parking at rung 5 with `[SYSV]`/`[READY]` genuinely absent.
EXPECT='[NK-RELOC-V2P] canonical PatchROM fix applied;;[ATA-ACCEPT] NativeATAMgr(AddATABus) guest call;;version=2 selector=0x93;;order=EC@;;>91@;;>20@;;:PASS;;[ATA-ACCEPT] boot-vcb=PASS;;[ATA-ACCEPT] summary native_addbus=PASS;;[SYSV] osVersion=0x0904;;[READY]'
