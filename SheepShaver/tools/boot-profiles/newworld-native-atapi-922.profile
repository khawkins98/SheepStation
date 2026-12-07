# Native 9.2.2 optical-media acceptance (#464).
#
# This inherits the proven KeyLargo/ATA-AIM machine recipe but deliberately has
# no prefs `cdrom` and no ATA boot image. Callers supply the read-only ISO via
# NS_M18_ATAPI_IMAGE; an optional sparse NS_M18_ATA_SLAVE_IMAGE is the separate
# writable installer target while the CD is master. This separation is the contract under test.
INHERIT=heavy-ata-aim-addbus
PREFS=SheepShaver/tools/prefs-templates/newworld-native-atapi-922.prefs
# Automount ATAPI/ATA media during NewWorld installer boot.
ENV='NS_M18_NW_DISK_AUTOMOUNT=1'
# This profile verifies the separate ATAPI acceptance contract below. Do not
# inherit the parent's default-off NativeATAMgr census into the install workload:
# it performs bookkeeping on every JIT block entry solely for AddBus diagnostics.
UNSET='NS_M18_ATA_ACCEPT'
TIMEOUT=180
LABEL='newworld-native-atapi-922'
ASSETS='rom-newworld trampoline-elf iso-922'
ATA_IMAGE=''
EXPECT='[ATAPI-ACCEPT] boot-vcb=PASS;;[ATAPI-SHARED] reads=;;[SYSV] osVersion=0x0922;;[READY] desktop settled'
