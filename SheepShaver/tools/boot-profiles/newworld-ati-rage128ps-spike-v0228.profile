# newworld-ati-rage128ps-spike on the supported Mac OS 9.2.2 ROM (#2503).
#
#   SheepShaver/tools/sheep boot --profile newworld-ati-rage128ps-spike-v0228 \
#       --system /path/to/private-copy-of-macos922-games-installed.dsk
#
#   NS_RAGE128PS_PROFILE=newworld-ati-rage128ps-spike-v0228 \
#       python3 SheepShaver/tools/ss-rage128ps-game-census.py ...
#
# Same Rage128Ps identity, PM4 and Finder HOSTDATA gates as the parent, but with the
# v02.28 ROM that universal 9.2.2 media carries instead of the 9.0.1/v02.27 ROM. It
# inherits the spike (not newworld-ati-cursor-v0228) so the census's "inherit this
# profile" contract holds and the graphics gates stay identical by construction.
# ASSETS drops `trampoline-elf`: `sheep` would hand the staged 9.0.1 MacOS.elf to a
# v02.28 ROM, which rejects it ([S2B-ASSET-MISMATCH]); the ROM carries its own.
# The parent stays on v02.27 and stays the census default: the census's game
# workloads have not been rerun on v02.28, and this profile does not claim they pass.
INHERIT=newworld-ati-rage128ps-spike
PREFS=SheepShaver/tools/prefs-templates/newworld-ati-hardcursor-v0228.prefs
ASSETS='rom-newworld-922'
LABEL='newworld-ati-rage128ps-spike-v0228'
# ROM guard only (the parent's EXPECT is empty): asserts the v02.28 cutover identity
# in-band so a stale template cannot run this arm on v02.27. Not a Finder witness.
EXPECT='identity=ecc6f29a'
