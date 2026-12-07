# Native 9.2.2 optical-media acceptance on the supported ROM (#464, #2503).
#
#   SheepShaver/tools/sheep boot --profile newworld-native-atapi-922-v0228 \
#       --optical /path/to/macos-922-universal.iso
#
# Same ATAPI-master contract as the parent, but booting universal 9.2.2 media with
# the v02.28 ROM that media carries instead of the 9.0.1/v02.27 ROM. ASSETS drops
# `trampoline-elf`: `sheep` would hand the staged 9.0.1 MacOS.elf to a v02.28 ROM,
# which rejects it ([S2B-ASSET-MISMATCH]); the ROM carries its own Trampoline.
# The cutover identity is asserted in-band so a run cannot pass on the wrong ROM.
# The parent stays: the native-install runner names it and passes the shared
# v02.27 prefs for both its 9.2.2 and 9.2.1 arms.
INHERIT=newworld-native-atapi-922
PREFS=SheepShaver/tools/prefs-templates/newworld-native-atapi-922-v0228.prefs
ASSETS='rom-newworld-922 iso-922'
LABEL='newworld-native-atapi-922-v0228'
# The [ATAPI-ACCEPT] boot-vcb line is printed at teardown only when NS_M18_ATA_ACCEPT
# or NS_M18_ATA_QUEUE_DUMP is set (shared/disk.cpp). The parent UNSETs the first to
# avoid its per-block AddBus census, which left its own EXPECT unreachable. The queue
# dump is a read-only teardown walk of the VCB queue, so it restores the witness
# without putting the census back on the boot path.
ENV='NS_M18_ATA_QUEUE_DUMP=1'
EXPECT='[ATAPI-ACCEPT] boot-vcb=PASS;;[ATAPI-SHARED] reads=;;identity=ecc6f29a;;[SYSV] osVersion=0x0922;;[READY] desktop settled'
