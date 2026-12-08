# #391 exact v02.28 compatibility confirmation. This profile uses the universal 9.2.2 media.
INHERIT=newworld-e2e
# Match the supported product's Ethernet hardware. Factory native PRAM selects
# EtherTalk; without a card the guest correctly posts a LocalTalk fallback alert.
# The 2026-11-01 same-ISO differential cleared it with GMAC, without PRAM edits.
# This does not enable networking in the v02.27 parent or prove routed AppleTalk.
ENV='NS_NW_GMAC=1'
PREFS=SheepShaver/tools/prefs-templates/newworld-e2e-v0228.prefs
LABEL='newworld-e2e-v0228'
ASSETS='rom-newworld-922 iso-922'
EXPECT='[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan 88/88, writes=1637, runtime publications=9, legacy-mutators=skipped, identity=ecc6f29a, adb=502fd750/500098a2, ticks-r24=5000bbd2, exc=1:50315624-50315640/503244e4-50324528, sony=00000000;;[SYSV] osVersion=0x0922;;[READY] desktop settled;;[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.;;[DUMP-DONE] atexit dumps complete'
