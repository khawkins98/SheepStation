# newworld-ati-cursor-adb on the supported Mac OS 9.2.2 ROM (#2503).
#
#   SheepShaver/tools/sheep boot --profile newworld-ati-cursor-adb-v0228 \
#       --system /path/to/private-copy-of-macos922-games-installed.dsk
#
# The ADB transport control for e2e-ati-video, which now boots
# newworld-ati-cursor-v0228. An ATI A/B is only readable when both arms run the
# same ROM, so this arm swaps the parent's 9.0.1/v02.27 ROM for the v02.28 ROM
# that universal 9.2.2 media carries. Nothing else changes: same gates, same ADB
# transport, same low-memory cursor trace.
# ASSETS drops `trampoline-elf`: `sheep` would hand the staged 9.0.1 MacOS.elf to a
# v02.28 ROM, which rejects it ([S2B-ASSET-MISMATCH]); the ROM carries its own.
# The parent remains the v02.27 arm for comparison with older evidence.
INHERIT=newworld-ati-cursor-adb
PREFS=SheepShaver/tools/prefs-templates/newworld-ati-hardcursor-adb-v0228.prefs
ASSETS='rom-newworld-922'
LABEL='newworld-ati-cursor-adb-v0228'
# ROM guard only: the parent's EXPECT is empty because this is a diagnostic arm, and
# this keeps that. The v02.28 cutover identity is asserted in-band so a stale prefs
# template cannot quietly run the arm on v02.27. It says nothing about reaching Finder.
EXPECT='identity=ecc6f29a'
