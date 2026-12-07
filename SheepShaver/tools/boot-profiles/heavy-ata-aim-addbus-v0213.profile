# #436 exact v02.13 all-guest ATA acceptance. The parent profile's ATA_IMAGE is
# intentionally inherited: a bare ss-slot-boot invocation omits that asset, which
# can turn "no medium" into a false guest-wall diagnosis. Launch with `sheep boot`.
INHERIT=heavy-ata-aim-addbus
PREFS=SheepShaver/tools/prefs-templates/newworld-v0213.prefs
ENV='NS_M18_V0213_EXPERIMENTAL=1 NS_M18_V0213_INTERRUPT_ATTACH=1 NS_M18_V0213_INTERRUPT_HELPER=1 NS_M18_V0213_INTERRUPT_CLOSURE=1 NS_M18_V0213_PPC_LOWMEM_ALIAS=1 NS_NW_HOST_IRQ=0 NS_GUEST_CLOCK_TRACE=1'
TIMEOUT=115
LABEL='heavy-ata-aim-addbus-v0213'
ASSETS='rom-newworld-904-v0213 iso-921'
