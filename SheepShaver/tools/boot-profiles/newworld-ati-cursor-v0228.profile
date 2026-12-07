# newworld-ati-cursor on the supported Mac OS 9.2.2 ROM (#2503).
#
#   SheepShaver/tools/sheep boot --profile newworld-ati-cursor-v0228 \
#       --system /path/to/private-copy-of-macos922-games-installed.dsk
#
# Same ATI display, hardware-cursor and motion bundle as the parent, but with the
# v02.28 ROM that universal Mac OS 9.2.2 media carries instead of the parent's
# 9.0.1/v02.27 ROM. `make e2e-ati-video` boots a 9.2.2 system disk, so this is the
# matched ROM/System pair the supported product path selects from that disk.
# ASSETS drops `trampoline-elf`: `sheep` would hand the staged 9.0.1 MacOS.elf to a
# v02.28 ROM, which rejects it ([S2B-ASSET-MISMATCH]); the ROM carries its own.
# The parent remains the v02.27 arm; its spike children inherit it unchanged.
INHERIT=newworld-ati-cursor
PREFS=SheepShaver/tools/prefs-templates/newworld-ati-hardcursor-v0228.prefs
ASSETS='rom-newworld-922'
LABEL='newworld-ati-cursor-v0228'
