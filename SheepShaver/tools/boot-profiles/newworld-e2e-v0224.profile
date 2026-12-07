# #391 exact v02.24 compatibility confirmation. The pinned release profile remains unchanged.
INHERIT=newworld-e2e
PREFS=SheepShaver/tools/prefs-templates/newworld-e2e-v0224.prefs
LABEL='newworld-e2e-v0224'
ASSETS='rom-newworld-921 iso-921'
EXPECT='[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan 87/87, writes=1636, runtime publications=9, legacy-mutators=skipped, identity=ed26a1ef, adb=502fd750/500097e2, ticks-r24=5000bb02, exc=1:50315604-50315620/50323638-5032367c, sony=00000000;;[SYSV] osVersion=0x0921;;[READY] desktop settled;;[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.;;[DUMP-DONE] atexit dumps complete'
