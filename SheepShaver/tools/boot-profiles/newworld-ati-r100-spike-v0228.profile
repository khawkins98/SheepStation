# newworld-ati-r100-spike on the supported Mac OS 9.2.2 ROM (#2503).
#
#   SheepShaver/tools/sheep boot --profile newworld-ati-r100-spike-v0228 \
#       --system /path/to/private-copy-of-macos922-games-installed.dsk
#
# Same bounded R100 identity spike as the parent, but with the v02.28 ROM that
# universal 9.2.2 media carries instead of the 9.0.1/v02.27 ROM. A research arm
# still supplies its own user-owned Rage6ag PEF via NS_EXPERIMENTAL_ATI_R100_NDRV;
# the boot that qualified this profile did not, so it certifies identity and boot
# on v02.28, not R100 drawing.
# ASSETS drops `trampoline-elf`: `sheep` would hand the staged 9.0.1 MacOS.elf to a
# v02.28 ROM, which rejects it ([S2B-ASSET-MISMATCH]); the ROM carries its own.
# The parent remains the v02.27 arm.
INHERIT=newworld-ati-r100-spike
PREFS=SheepShaver/tools/prefs-templates/newworld-ati-hardcursor-v0228.prefs
ASSETS='rom-newworld-922'
LABEL='newworld-ati-r100-spike-v0228'
# ROM guard only (the parent's EXPECT is empty): asserts the v02.28 cutover identity
# in-band so a stale template cannot run this arm on v02.27. Not a Finder witness.
EXPECT='identity=ecc6f29a'
