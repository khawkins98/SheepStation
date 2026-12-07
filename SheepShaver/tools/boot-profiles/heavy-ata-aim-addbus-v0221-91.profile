# #974 first authentic matched Mac OS 9.1 / NanoKernel v02.21 ATA boot.
# The parent supplies the graduated ATA/AIM/AddBus path; only the exact ROM,
# System, local clock trace, and expected guest version differ.
# Run 20260813-175421.6944 reaches program_max=3 with a live scheduler but no
# NativeATAMgr call; these expectations name the downstream target it did not reach.
INHERIT=heavy-ata-aim-addbus
PREFS=SheepShaver/tools/prefs-templates/newworld-e2e-v0221.prefs
ENV='NS_M18_V0213_INTERRUPT_ATTACH=1 NS_M18_V0213_INTERRUPT_HELPER=1 NS_M18_V0213_INTERRUPT_CLOSURE=1 NS_M18_V0213_PPC_LOWMEM_ALIAS=1 NS_NW_HOST_IRQ=0 NS_GUEST_CLOCK_TRACE=1'
TIMEOUT=115
LABEL='heavy-ata-aim-addbus-v0221-91'
ASSETS='rom-newworld-91-v0221 iso-91'
ATA_IMAGE=disk-ata-91
EXPECT='[NK-RELOC-V2P] canonical PatchROM fix applied;;[ATA-ACCEPT] NativeATAMgr(AddATABus) guest call;;version=2 selector=0x93;;order=EC@;;>91@;;>20@;;:PASS;;[ATA-ACCEPT] boot-vcb=PASS;;[ATA-ACCEPT] summary native_addbus=PASS;;[SYSV] osVersion=0x0910;;[READY]'
