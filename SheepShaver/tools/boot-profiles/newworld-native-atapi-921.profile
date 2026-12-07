# Prospective Mac OS 9.2.1 native optical install arm (#1151).
#
# Transport and target topology reuse the verified 9.2.2 native journey: the
# read-only installer is ATAPI master and the caller-owned fresh target is ATA
# slave. The 9.2.1 UI grammar is not yet banked; its runner fails closed on any
# screen not recognized by semantic controls and must retain the first such UI.
INHERIT=heavy-ata-aim-addbus
PREFS=SheepShaver/tools/prefs-templates/newworld-native-atapi-922.prefs
# Automount ATAPI/ATA media during NewWorld installer boot.
ENV='NS_M18_NW_DISK_AUTOMOUNT=1'
UNSET='NS_M18_ATA_ACCEPT'
TIMEOUT=180
LABEL='newworld-native-atapi-921'
ASSETS='rom-newworld trampoline-elf iso-921'
ATA_IMAGE=''
EXPECT='[ATAPI-ACCEPT] boot-vcb=PASS;;[ATAPI-SHARED] reads=;;[SYSV] osVersion=0x0921;;[READY] desktop settled'
