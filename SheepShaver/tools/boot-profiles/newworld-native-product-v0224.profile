# Exact supported family selection; automatic and manual paths share this contract.
# Matching Trampoline comes from the ROM container; no separately staged ELF.
INHERIT=newworld-native-product
PREFS=SheepShaver/tools/prefs-templates/newworld-native-product-v0224.prefs
ASSETS='rom-newworld-921'
# #2670 B4: the GMAC network card is on only for the measured v02.28 / 9.2.2 pairing.
UNSET='NS_NW_GMAC'
LABEL='newworld-native-product-v0224'
