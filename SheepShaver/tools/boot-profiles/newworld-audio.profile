# Sound Manager HLE acceptance profile. The audio runner supplies a private
# 9.2.2 benchmark/apps disk, not the parent's 9.2.1 installer. Keep the v02.27
# ROM contract and all lifecycle witnesses, but require the actual guest System:
# inheriting 0x0921 rejects even an authentic 9.2.2 POWERDOWN (#1867).
INHERIT=newworld-e2e
ENV='SDL_AUDIODRIVER=disk'
PREFS=SheepShaver/tools/prefs-templates/newworld-audio.prefs
LABEL='newworld-audio'
EXPECT='[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan 87/87, writes=1636, runtime publications=9, legacy-mutators=skipped, identity=ec86128e, adb=502fd750/500098a2, ticks-r24=5000bbd2, exc=1:50315624-50315640/503244e4-50324528, sony=00000000;;[SYSV] osVersion=0x0922;;[READY] desktop settled;;[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.;;[DUMP-DONE] atexit dumps complete'
