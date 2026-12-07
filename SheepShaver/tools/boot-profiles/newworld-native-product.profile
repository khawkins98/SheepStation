# SheepStation's native two-device Mac OS 9.2.2 install lifecycle (#506).
# Callers supply either --optical ISO --target DISK (installer) or --system DISK
# (provisional/installed target boot). No ISO asset is pinned into this product contract.
INHERIT=newworld-product-base
PREFS=SheepShaver/tools/prefs-templates/newworld-native-product.prefs
# #2670 B4: the modelled Apple GMAC (Sun GEM, PCI 106b:0021) is this product's network card.
# It is OFF in code (MachineEnvFlag) and switched on HERE, for the managed native product
# family only, because that is where the gate-on/off evidence exists: v02.28 x universal
# 9.2.2 x VM declined (#2672-#2674 and this flip). Research rigs (heavy-*, v02.27 newworld-e2e)
# keep the gate-off machine they were measured on; the supported v02.28 e2e sibling also
# enables this card. Mac OS 9.2.2's own ROM gmac lanLib drives it;
# the `ether` pref picks the host side (slirp/VDE), and with no `ether` the card is present
# but unconnected (TCP/IP self-assigns 169.254.x.x; boots and Network Browser
# open normally, n=1 in #2670 B4). Roll back with --env NS_NW_GMAC=0
# (a profile ENV outranks the ambient environment). The v0224/v0227 children UNSET it: their
# ROMs were not measured with the card.
ENV='NS_NW_GMAC=1'
TIMEOUT=240
LABEL='newworld-native-product'
EXPECT=''
