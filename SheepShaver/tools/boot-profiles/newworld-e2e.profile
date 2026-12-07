# NewWorld visual lifecycle gate: 9.2 media -> settled Finder pixels -> authentic powerdown.
# Driven by `make e2e-newworld` / e2e/run_newworld.py, which supplies --media iso-921,
# captures two required VNC frames, sends SIGUSR1 to the slot lease PID, and exports timing JSON.
INHERIT=heavy-finder
ENV='NS_GUEST_CLOCK_TRACE=1'
PREFS=SheepShaver/tools/prefs-templates/newworld-e2e.prefs
TIMEOUT=240
LABEL='newworld-e2e'
EXPECT='[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan 87/87, writes=1636, runtime publications=9, legacy-mutators=skipped, identity=ec86128e, adb=502fd750/500098a2, ticks-r24=5000bbd2, exc=1:50315624-50315640/503244e4-50324528, sony=00000000;;[SYSV] osVersion=0x0921;;[READY] desktop settled;;[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.;;[DUMP-DONE] atexit dumps complete'
